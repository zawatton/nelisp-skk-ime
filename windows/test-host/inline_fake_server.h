// SPDX-License-Identifier: GPL-3.0-or-later
// In-process loopback stand-in for the Emacs side of the inline protocol.
// Discovery is by NELISP_IME_INLINE_DIR/<pid>.json, exactly as the DLL reads it.
#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "ws2_32.lib")

class FakeInlineServer {
 public:
  explicit FakeInlineServer(const std::filesystem::path& directory) : directory_(directory) {
    WSADATA startup{}; WSAStartup(MAKEWORD(2, 2), &startup);
    std::filesystem::create_directories(directory_);
    listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{}; address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    int length = sizeof(address);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    listen(listener_, 4);
    SetEnvironmentVariableW(L"NELISP_IME_INLINE_DIR", directory_.c_str());
    WriteDiscovery(port_);
    thread_ = std::thread([this] { Run(); });
  }
  ~FakeInlineServer() {
    stop_ = true; thread_.join();
    closesocket(listener_);
    std::error_code ignored;
    std::filesystem::remove(DiscoveryPath(), ignored);
    WSACleanup();
  }
  // Point discovery at a port nobody listens on (a failed TCP connect), or back.
  void PointAtDeadPort() { WriteDiscovery(1); }
  void RestoreDiscovery() { WriteDiscovery(port_); }
  // Close any connection whose HELLO carries words (an older Emacs package).
  void RejectHelloWords(bool value) { reject_words_ = value; }
  // Close every connection right after HELLO, before OK.
  void RejectAll(bool value) { reject_all_ = value; }
  void Send(const std::string& line) { std::lock_guard lock(mutex_); outgoing_ += line + "\n"; }
  void Disconnect() { drop_ = true; }
  std::vector<std::string> Hellos() { std::lock_guard lock(mutex_); return hellos_; }
  std::vector<std::string> Received() { std::lock_guard lock(mutex_); return received_; }
  unsigned Accepted() const { return accepted_; }
  unsigned Authenticated() const { return authenticated_; }
  bool Connected() const { return connected_; }
  static std::string Token() { return "0123456789abcdef0123456789abcdef"; }

 private:
  std::filesystem::path DiscoveryPath() const {
    return directory_ / (std::to_wstring(GetCurrentProcessId()) + L".json");
  }
  void WriteDiscovery(int port) {
    std::ofstream(DiscoveryPath(), std::ios::binary | std::ios::trunc)
        << "{\"version\":1,\"port\":" << port << ",\"token\":\"" << Token() << "\"}";
  }
  void Run() {
    SOCKET client = INVALID_SOCKET; std::string incoming; bool authed = false;
    const auto close_client = [&] {
      if (client != INVALID_SOCKET) closesocket(client);
      client = INVALID_SOCKET; connected_ = false; authed = false; incoming.clear();
    };
    while (!stop_) {
      fd_set set; FD_ZERO(&set); timeval wait{0, 10000};
      if (client == INVALID_SOCKET) {
        FD_SET(listener_, &set);
        if (select(0, &set, nullptr, nullptr, &wait) > 0) {
          client = accept(listener_, nullptr, nullptr);
          if (client != INVALID_SOCKET) {
            u_long blocking = 0; ioctlsocket(client, FIONBIO, &blocking);
            ++accepted_; connected_ = true;
          }
        }
        continue;
      }
      if (drop_.exchange(false)) { close_client(); continue; }
      if (authed) {
        std::string pending;
        { std::lock_guard lock(mutex_); pending.swap(outgoing_); }
        if (!pending.empty()) send(client, pending.data(), static_cast<int>(pending.size()), 0);
      }
      FD_SET(client, &set);
      if (select(0, &set, nullptr, nullptr, &wait) <= 0) continue;
      char buffer[1024]; int count = recv(client, buffer, sizeof(buffer), 0);
      if (count <= 0) { close_client(); continue; }
      incoming.append(buffer, count);
      size_t end;
      while (client != INVALID_SOCKET && (end = incoming.find('\n')) != std::string::npos) {
        const std::string line = incoming.substr(0, end); incoming.erase(0, end + 1);
        if (line.rfind("HELLO ", 0) == 0) {
          size_t words = 0;
          for (size_t i = 0; i < line.size(); ++i) if (line[i] == ' ') ++words;
          { std::lock_guard lock(mutex_); hellos_.push_back(line); outgoing_.clear(); }
          if (reject_all_ || (reject_words_ && words > 3)) { close_client(); break; }
          send(client, "OK 1\n", 5, 0);
          authed = true; ++authenticated_;
        } else {
          std::lock_guard lock(mutex_); received_.push_back(line);
        }
      }
    }
    close_client();
  }
  std::filesystem::path directory_;
  SOCKET listener_ = INVALID_SOCKET;
  int port_ = 0;
  std::thread thread_;
  std::mutex mutex_;
  std::string outgoing_;
  std::vector<std::string> hellos_, received_;
  std::atomic<bool> stop_{false}, drop_{false}, reject_words_{false}, reject_all_{false}, connected_{false};
  std::atomic<unsigned> accepted_{0}, authenticated_{0};
};
