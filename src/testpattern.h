#pragma once

#include <cstdint>
#include <vector>

namespace qilantep::graphics
{

/**
 * A static, fully in-memory colored test pattern.
 */
class TestPattern
{
public:
	TestPattern(std::uint32_t width, std::uint32_t height);

	[[nodiscard]] std::uint32_t width() const;
	[[nodiscard]] std::uint32_t height() const;
	[[nodiscard]] std::uint32_t bytesPerPixel() const;
	[[nodiscard]] std::uint32_t scanline() const;
	[[nodiscard]] const std::uint8_t* data() const;

private:
	void render();

	std::uint32_t width_;
	std::uint32_t height_;
	std::vector<std::uint8_t> pixels_;
};

} // namespace qilantep::graphics
