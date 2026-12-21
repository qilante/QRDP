#include "auth.h"

#include <cstddef>
#include <string_view>
#include <utility>

namespace qilantep
{
namespace
{

constexpr bool equalsConstantTime(std::string_view a, std::string_view b)
{
	if (a.size() != b.size())
		return false;

	unsigned char result = 0;
	for (std::size_t i = 0; i < a.size(); ++i)
		result |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);

	return result == 0;
}

} // namespace

Authenticator::Authenticator(std::string username, std::string password)
  : username_(std::move(username)), password_(std::move(password))
{
}

bool Authenticator::hasCredentials() const
{
	return !username_.empty() && !password_.empty();
}

std::string_view Authenticator::username() const
{
	return username_;
}

bool Authenticator::verify(std::string_view username, std::string_view password) const
{
	if (!hasCredentials())
		return false;

	return equalsConstantTime(username_, username) && equalsConstantTime(password_, password);
}

} // namespace qilantep
