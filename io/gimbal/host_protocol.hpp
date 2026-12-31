#ifndef IO_GIMBAL_HOST_PROTOCOL_HPP
#define IO_GIMBAL_HOST_PROTOCOL_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace io::host_protocol
{
struct __attribute__((packed)) Imu
{
  uint32_t timestamp;
  float accel[3];
  float gyro[3];
  float quaternion[4];
};

struct __attribute__((packed)) GimbalCommand
{
  uint8_t valid;
  uint8_t fire;
  float yaw;
  float pitch;
  float yaw_vel;
  float pitch_vel;
};

static_assert(sizeof(Imu) == 44);
static_assert(sizeof(GimbalCommand) == 18);
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);

inline uint16_t crc16(const uint8_t * data, size_t size)
{
  uint16_t crc = 0xffff;
  for (size_t i = 0; i < size; ++i) {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : crc << 1;
  }
  return crc;
}

inline std::array<uint8_t, 26> encode(const GimbalCommand & command)
{
  std::array<uint8_t, 26> frame{};
  frame[0] = 0xa5;
  frame[1] = 0x5a;
  frame[2] = 0x01;
  frame[3] = 0x02;
  frame[4] = sizeof(command);
  std::memcpy(frame.data() + 6, &command, sizeof(command));
  const auto crc = crc16(frame.data() + 2, 4 + sizeof(command));
  frame[24] = static_cast<uint8_t>(crc);
  frame[25] = static_cast<uint8_t>(crc >> 8);
  return frame;
}

class Parser
{
public:
  bool input(const uint8_t * data, size_t size, Imu & latest)
  {
    buffer_.insert(buffer_.end(), data, data + size);
    bool received = false;
    while (buffer_.size() >= 6) {
      if (buffer_[0] != 0xa5 || buffer_[1] != 0x5a) {
        buffer_.erase(buffer_.begin());
        continue;
      }
      const auto length = static_cast<size_t>(buffer_[4] | (buffer_[5] << 8));
      if (length > 256) {
        buffer_.erase(buffer_.begin());
        continue;
      }
      const auto frame_size = length + 8;
      if (buffer_.size() < frame_size) break;
      const auto expected = crc16(buffer_.data() + 2, length + 4);
      const auto actual =
        static_cast<uint16_t>(buffer_[frame_size - 2] | (buffer_[frame_size - 1] << 8));
      if (expected != actual) {
        buffer_.erase(buffer_.begin());
        continue;
      }
      const auto id = static_cast<uint16_t>(buffer_[2] | (buffer_[3] << 8));
      if (id == 0x101 && length == sizeof(Imu)) {
        std::memcpy(&latest, buffer_.data() + 6, sizeof(Imu));
        received = true;
      }
      buffer_.erase(buffer_.begin(), buffer_.begin() + frame_size);
    }
    return received;
  }

  void clear() { buffer_.clear(); }

private:
  std::vector<uint8_t> buffer_;
};
}  // namespace io::host_protocol

#endif  // IO_GIMBAL_HOST_PROTOCOL_HPP
