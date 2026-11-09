// 5G-MAG Reference Tools
// MBMS Modem Process
//
// Copyright (C) 2021 Klaus Kühnhammer (Österreichische Rundfunksender GmbH & Co KG)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include "Gw.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <net/if.h>
#ifdef __APPLE__
#include <net/if_utun.h>
#include <netinet/in_var.h>
#include <sys/kern_control.h>
#include <sys/sys_domain.h>
#include <sys/uio.h>
#else
#include <linux/if_tun.h>
#endif
#include <netinet/ip.h>
#include <netinet/udp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "spdlog/spdlog.h"

void Gw::write_pdu_mch(uint32_t mch_idx, uint32_t lcid, srsran::unique_byte_buffer_t pdu) {
  char* err_str = nullptr;
  if (pdu->N_bytes > 2) {
    spdlog::debug("GW: RX MCH PDU ({} B), MCH idx {}. Stack latency: {} us", pdu->N_bytes, mch_idx,  pdu->get_latency_us().count());

    if (_tun_fd < 0) {
      spdlog::warn("TUN/TAP not up - dropping gw RX message\n");
    } else {
      // BSD-style header structs: available on both glibc and macOS
      auto ip_hdr = reinterpret_cast<struct ip*>(pdu->msg);
      if (ip_hdr->ip_p == 17 /*UDP*/) {
        auto udp_hdr = reinterpret_cast<udphdr*>(pdu->msg + 4U * ip_hdr->ip_hl);
        char dest[INET6_ADDRSTRLEN] = "";   // NOLINT
        inet_ntop(AF_INET, (const void*)&ip_hdr->ip_dst, dest, sizeof(dest));

        _phy.set_dest_for_lcid(mch_idx, lcid, std::string(dest) + ":" + std::to_string(ntohs(udp_hdr->uh_dport)));

        auto ptr = reinterpret_cast<uint16_t*>(ip_hdr);
        int32_t sum = 0;
        sum += *ptr++;   // ihl / version / dscp
        sum += *ptr++;   // total len
        sum += *ptr++;   // id
        sum += *ptr++;   // frag offset
        sum += *ptr++;   // ttl + protocol
        ptr++;           // skip checksum
        sum += *ptr++;   // src
        sum += *ptr++;   // src
        sum += *ptr++;   // dst
        sum += *ptr;     // dst

        sum = (sum >> 16) + (sum & 0xffff);
        sum += (sum >> 16);

        uint16_t chk = ~sum;
        if (ip_hdr->ip_sum != chk) {
          spdlog::info("Wrong IP header checksum {}, should be {}. Correcting.", ip_hdr->ip_sum, chk);
          ip_hdr->ip_sum = chk;
        }
      }

      _wr_mutex.lock();
#ifdef __APPLE__
      // utun expects a 4-byte protocol family header in front of every packet
      uint32_t af = htonl((pdu->msg[0] >> 4) == 6 ? AF_INET6 : AF_INET);
      struct iovec iov[2] = {{&af, sizeof(af)}, {pdu->msg, pdu->N_bytes}};
      int n = writev(_tun_fd, iov, 2);
      if (n > 0) {
        n -= static_cast<int>(sizeof(af));
      }
#else
      int n = write(_tun_fd, pdu->msg, pdu->N_bytes);
#endif
      _wr_mutex.unlock();

      if (n > 0 && (pdu->N_bytes != static_cast<uint32_t>(n))) {
        spdlog::warn("DL TUN/TAP short write");
      }
      if (n == 0) {
        spdlog::warn("DL TUN/TAP 0 write");
      }
      if (n < 0) {
        err_str = strerror(errno);
        spdlog::warn("DL TUN/TAP write error  {}", err_str);
      }
    }
  }
}

Gw::~Gw() {
  if (_tun_fd != -1) {
    close(_tun_fd);
  }
}

#ifdef __APPLE__
void Gw::init() {
  // macOS: create a utun interface via the kernel control socket. The interface
  // lives as long as this process keeps the descriptor open.
  // MODEM_TUN_INTERFACE=utunN requests a specific unit, anything else picks the
  // next free one. MODEM_TUN_ADDRESS (optional) is assigned to the interface.
  _tun_fd = socket(PF_SYSTEM, SOCK_DGRAM, SYSPROTO_CONTROL);
  if (0 > _tun_fd) {
    spdlog::error("Failed to open utun control socket: {}", strerror(errno));
    _tun_fd = -1;
    return;
  }

  struct ctl_info info = {};
  strlcpy(info.ctl_name, UTUN_CONTROL_NAME, sizeof(info.ctl_name));
  if (0 > ioctl(_tun_fd, CTLIOCGINFO, &info)) {
    spdlog::error("Failed to look up utun control: {}", strerror(errno));
    close(_tun_fd);
    _tun_fd = -1;
    return;
  }

  uint32_t unit = 0;  // 0 = let the kernel choose
  const char* req_name = std::getenv("MODEM_TUN_INTERFACE");
  if (req_name != nullptr && strncmp(req_name, "utun", 4) == 0 && req_name[4] != 0) {
    unit = static_cast<uint32_t>(std::strtoul(req_name + 4, nullptr, 10)) + 1;
  }

  struct sockaddr_ctl addr = {};
  addr.sc_len = sizeof(addr);
  addr.sc_family = AF_SYSTEM;
  addr.ss_sysaddr = AF_SYS_CONTROL;
  addr.sc_id = info.ctl_id;
  addr.sc_unit = unit;
  if (0 > connect(_tun_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr))) {
    spdlog::error("Failed to create utun interface (are you root?): {}", strerror(errno));
    close(_tun_fd);
    _tun_fd = -1;
    return;
  }
  fcntl(_tun_fd, F_SETFD, FD_CLOEXEC);

  char ifname[IFNAMSIZ] = {};
  socklen_t ifname_len = sizeof(ifname);
  if (0 > getsockopt(_tun_fd, SYSPROTO_CONTROL, UTUN_OPT_IFNAME, ifname, &ifname_len)) {
    spdlog::warn("Could not read utun interface name: {}", strerror(errno));
  }
  spdlog::info("TUN interface {} created (fd {})", ifname, _tun_fd);

  const char* tun_addr = std::getenv("MODEM_TUN_ADDRESS");
  if (tun_addr != nullptr && *tun_addr != 0) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifaliasreq ifra = {};
    strlcpy(ifra.ifra_name, ifname, sizeof(ifra.ifra_name));
    auto* a = reinterpret_cast<struct sockaddr_in*>(&ifra.ifra_addr);
    auto* d = reinterpret_cast<struct sockaddr_in*>(&ifra.ifra_broadaddr);
    auto* m = reinterpret_cast<struct sockaddr_in*>(&ifra.ifra_mask);
    a->sin_len = d->sin_len = m->sin_len = sizeof(struct sockaddr_in);
    a->sin_family = d->sin_family = m->sin_family = AF_INET;
    if (inet_pton(AF_INET, tun_addr, &a->sin_addr) != 1) {
      spdlog::error("Invalid MODEM_TUN_ADDRESS {}", tun_addr);
    } else {
      d->sin_addr = a->sin_addr;  // point-to-point: destination = local address
      m->sin_addr.s_addr = htonl(0xFFFFFF00);
      if (0 > ioctl(s, SIOCAIFADDR, &ifra)) {
        spdlog::warn("Failed to set address {} on {}: {}", tun_addr, ifname, strerror(errno));
      } else {
        spdlog::info("Assigned {} to {}", tun_addr, ifname);
      }
    }
    struct ifreq ifr = {};
    strlcpy(ifr.ifr_name, ifname, sizeof(ifr.ifr_name));
    if (0 == ioctl(s, SIOCGIFFLAGS, &ifr)) {
      ifr.ifr_flags |= IFF_UP;
      ioctl(s, SIOCSIFFLAGS, &ifr);
    }
    close(s);
  }
}
#else
void Gw::init() {
  char* err_str = nullptr;
  struct ifreq ifr = {};

  _tun_fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
  spdlog::info("TUN file descriptor {}", _tun_fd);
  if (0 > _tun_fd) {
    err_str = strerror(errno);
    spdlog::error("Failed to open TUN device {}", err_str);
    _tun_fd = -1;
  }

  std::string dev_name = "mbms_modem_tun";
  if (nullptr != std::getenv("MODEM_TUN_INTERFACE")) {
    dev_name = std::getenv("MODEM_TUN_INTERFACE");
  }

  memset(&ifr, 0, sizeof(ifr));
  ifr.ifr_flags = IFF_UP | IFF_TUN | IFF_NO_PI;
  strncpy(ifr.ifr_ifrn.ifrn_name, dev_name.c_str(),
          std::min(dev_name.length(), static_cast<size_t>(IFNAMSIZ - 1)));
  ifr.ifr_ifrn.ifrn_name[IFNAMSIZ - 1] = 0;

  if (0 > ioctl(_tun_fd, TUNSETIFF, &ifr)) {
    err_str = strerror(errno);
    spdlog::error("Failed to set TUN device name {}", err_str);
    close(_tun_fd);
    _tun_fd = -1;
  }

  if (0 > ioctl(_tun_fd, TUNSETPERSIST, 1)) {
    err_str = strerror(errno);
    spdlog::warn("Failed to set TUNSETPERSIST\n");
  }
}
#endif  // __APPLE__
