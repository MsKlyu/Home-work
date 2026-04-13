#include <iostream>
#include <vector>
#include <thread>
#include <mutex>
#include <unistd.h>
#include <arpa/inet.h>
#include <cstring>
#include <algorithm>
#include <sstream>
#include <string>

#define PORT 8080

std::vector<int> clients;
std::mutex clients_mutex;

const std::string MODBUS_IP = "127.0.0.1";
const int MODBUS_PORT = 502;

uint16_t read_holding_register(uint16_t addr)
{
  int sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock < 0)
  {
    perror("socket failed");
    return 0xFFFF;
  }

  struct sockaddr_in server_addr;
  server_addr.sin_family = AF_INET;
  server_addr.sin_port = htons(MODBUS_PORT);
  if (inet_pton(AF_INET, MODBUS_IP.c_str(), &server_addr.sin_addr) <= 0)
  {
    perror("inet_pton failed");
    close(sock);
    return 0xFFFF;
  }

  if (connect(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
  {
    perror("connect failed");
    close(sock);
    return 0xFFFF;
  }

  // Modbus TCP запрос: Read Holding Register (0x03)
  uint8_t request[12] = {
      0x00, 0x01,                        // Transaction ID
      0x00, 0x00,                        // Protocol ID
      0x00, 0x06,                        // Length
      0x01,                              // Unit ID
      0x03,                              // Function Code
      static_cast<uint8_t>(addr >> 8),   // Address HI
      static_cast<uint8_t>(addr & 0xFF), // Address LO
      0x00, 0x01                         // Quantity = 1
  };

  send(sock, request, sizeof(request), 0);

  uint8_t response[256];
  int len = read(sock, response, sizeof(response));
  close(sock);

  if (len < 9)
  {
    std::cerr << "Invalid Modbus read response (len=" << len << ")\n";
    return 0xFFFF;
  }

  if (response[7] != 0x03)
  {
    std::cerr << "Modbus error response, function code: " << std::hex << (int)response[7] << std::dec << "\n";
    return 0xFFFF;
  }

  // Значение из двух байт (байт 9 и 10)
  uint16_t value = (response[9] << 8) | response[10];
  return value;
}

// Запись одного Holding Register (функция 0x06)
bool write_holding_register(uint16_t addr, uint16_t value)
{
  int sock = socket(AF_INET, SOCK_STREAM, 0);
  if (sock < 0)
  {
    perror("socket failed");
    return false;
  }

  struct sockaddr_in server_addr;
  server_addr.sin_family = AF_INET;
  server_addr.sin_port = htons(MODBUS_PORT);
  if (inet_pton(AF_INET, MODBUS_IP.c_str(), &server_addr.sin_addr) <= 0)
  {
    perror("inet_pton failed");
    close(sock);
    return false;
  }

  if (connect(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0)
  {
    perror("connect failed");
    close(sock);
    return false;
  }

  // Modbus TCP запрос: Write Single Register (0x06)
  uint8_t request[12] = {
      0x00, 0x01,                        // Transaction ID
      0x00, 0x00,                        // Protocol ID
      0x00, 0x06,                        // Length
      0x01,                              // Unit ID
      0x06,                              // Function Code
      static_cast<uint8_t>(addr >> 8),   // Address HI
      static_cast<uint8_t>(addr & 0xFF), // Address LO
      static_cast<uint8_t>(value >> 8),  // Value HI
      static_cast<uint8_t>(value & 0xFF) // Value LO
  };

  send(sock, request, sizeof(request), 0);

  uint8_t response[12];
  int len = read(sock, response, sizeof(response));
  close(sock);

  if (len != 12)
  {
    std::cerr << "Invalid Modbus write response (len=" << len << ")\n";
    return false;
  }

  // Проверка, что ответ содержит ту же функцию 0x06
  if (response[7] != 0x06)
  {
    std::cerr << "Modbus write error response\n";
    return false;
  }

  // Дополнительно можно проверить адрес и значение в ответе
  uint16_t resp_addr = (response[8] << 8) | response[9];
  uint16_t resp_val = (response[10] << 8) | response[11];
  if (resp_addr != addr || resp_val != value)
  {
    std::cerr << "Write echo mismatch\n";
    return false;
  }

  return true;
}

// Рассылка сообщения всем клиентам
void broadcast(const std::string &message, int sender_socket)
{
  std::lock_guard<std::mutex> lock(clients_mutex);
  for (int client : clients)
  {
    if (client != sender_socket)
    {
      send(client, message.c_str(), message.size(), 0);
    }
  }
}

// Обработка клиента
void handle_client(int client_socket)
{
  char buffer[1024];

  while (true)
  {
    memset(buffer, 0, sizeof(buffer));
    int bytes = read(client_socket, buffer, sizeof(buffer));

    if (bytes <= 0)
    {
      std::cout << "Client disconnected\n";
      close(client_socket);

      std::lock_guard<std::mutex> lock(clients_mutex);
      clients.erase(std::remove(clients.begin(), clients.end(), client_socket), clients.end());
      break;
    }

    std::string msg(buffer);
    std::cout << "Message: " << msg;

    // Убираем символы перевода строки
    msg.erase(std::remove(msg.begin(), msg.end(), '\n'), msg.end());

    // === Обработка команды "read" ===
    if (msg.rfind("read", 0) == 0)
    {
      std::istringstream iss(msg);
      std::string cmd;
      int address;
      std::string reg_type;
      iss >> cmd >> address >> reg_type;

      if (reg_type != "HR" && reg_type != "hr")
      {
        std::string response = "Error: unsupported register type. Use HR\n";
        send(client_socket, response.c_str(), response.size(), 0);
        continue;
      }

      uint16_t val = read_holding_register(static_cast<uint16_t>(address));
      if (val == 0xFFFF)
      {
        std::string response = "Error: failed to read holding register " + std::to_string(address) + "\n";
        send(client_socket, response.c_str(), response.size(), 0);
      }
      else
      {
        std::string response = "HR[" + std::to_string(address) + "] = " + std::to_string(val) + "\n";
        send(client_socket, response.c_str(), response.size(), 0);
      }
    }
    // === Обработка команды "write" ===
    else if (msg.rfind("write", 0) == 0)
    {
      std::istringstream iss(msg);
      std::string cmd;
      int address;
      int value;
      iss >> cmd >> address >> value;

      if (value < 0 || value > 65535)
      {
        std::string response = "Error: value out of range (0-65535)\n";
        send(client_socket, response.c_str(), response.size(), 0);
        continue;
      }

      bool ok = write_holding_register(static_cast<uint16_t>(address), static_cast<uint16_t>(value));
      if (!ok)
      {
        std::string response = "Error: failed to write to holding register " + std::to_string(address) + "\n";
        send(client_socket, response.c_str(), response.size(), 0);
      }
      else
      {
        std::string response = "Success: wrote " + std::to_string(value) + " to HR[" + std::to_string(address) + "]\n";
        send(client_socket, response.c_str(), response.size(), 0);
      }
    }
    // === Обработка команды "test" (старая) ===
    else if (msg == "test")
    {
      int value = read_holding_register(0); // используем новую функцию, читаем регистр 0
      std::string response;
      if (value >= 0 && value != 0xFFFF)
      {
        response = "Modbus register 0 value: " + std::to_string(value) + "\n";
      }
      else
      {
        response = "Modbus read error\n";
      }
      send(client_socket, response.c_str(), response.size(), 0);
    }
    // === Обычное сообщение чата ===
    else
    {
      broadcast(msg, client_socket);
    }
  }
}

int server()
{
  int server_fd, client_socket;
  struct sockaddr_in address;

  server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd < 0)
  {
    perror("socket failed");
    return 1;
  }

  address.sin_family = AF_INET;
  address.sin_addr.s_addr = INADDR_ANY;
  address.sin_port = htons(PORT);

  if (bind(server_fd, (struct sockaddr *)&address, sizeof(address)) < 0)
  {
    perror("bind failed");
    return 1;
  }

  if (listen(server_fd, 10) < 0)
  {
    perror("listen failed");
    return 1;
  }

  std::cout << "Chat server started on port " << PORT << std::endl;

  while (true)
  {
    client_socket = accept(server_fd, nullptr, nullptr);
    if (client_socket < 0)
    {
      perror("accept failed");
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(clients_mutex);
      clients.push_back(client_socket);
    }

    std::thread(handle_client, client_socket).detach();
  }

  close(server_fd);
  return 0;
}