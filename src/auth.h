#pragma once

#include <string>
#include <string_view>

namespace qilantep
{

/**
 * Holds the single set of credentials QilanteRDP accepts.
 *
 * The server fails closed: if no credentials are configured, no session is
 * ever allowed.
 */
class Authenticator
{
public:
	Authenticator() = default;
	Authenticator(std::string username, std::string password);

	[[nodiscard]] bool hasCredentials() const;
	[[nodiscard]] std::string_view username() const;

	/** Constant-time comparison of the supplied credentials. */
	[[nodiscard]] bool verify(std::string_view username, std::string_view password) const;

private:
	std::string username_;
	std::string password_;
};

} // namespace qilantep
