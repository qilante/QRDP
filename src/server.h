#pragma once

#include <memory>
#include <string>

#include "config.h"

namespace qilantep
{

/**
 * Owns the FreeRDP listener and the per-peer threads.
 *
 * TLS sessions with a static or captured display.
 */
class RdpServer
{
public:
	explicit RdpServer(const Config& config);
	~RdpServer();

	RdpServer(const RdpServer&) = delete;
	RdpServer& operator=(const RdpServer&) = delete;

	/** Binds the listening socket and starts accepting peers. */
	[[nodiscard]] bool start(std::string& error);

	/** Blocks until stop() is called or the listener fails. */
	int run();

	void stop();

private:
	class Impl;
	std::unique_ptr<Impl> impl_;
};

} // namespace qilantep
