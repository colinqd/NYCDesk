#include "nycdesk/common/zeroize.hpp"

namespace nycdesk {

void SecureZero(void* data, std::size_t size) noexcept {
  if (data == nullptr || size == 0) {
    return;
  }
  volatile unsigned char* bytes = static_cast<volatile unsigned char*>(data);
  for (std::size_t index = 0; index < size; ++index) {
    bytes[index] = 0;
  }
}

void SecureZeroString(std::string* value) noexcept {
  if (value == nullptr || value->empty()) {
    return;
  }
  SecureZero(value->data(), value->size());
  value->clear();
  value->shrink_to_fit();
}

}  // namespace nycdesk
