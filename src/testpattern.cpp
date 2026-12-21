#include "testpattern.h"

#include <algorithm>
#include <cstddef>

namespace qilantep::graphics
{
namespace
{

constexpr std::uint32_t kBytesPerPixel = 3;
constexpr std::uint32_t kBorder = 6;

struct Rgb
{
	std::uint8_t r;
	std::uint8_t g;
	std::uint8_t b;
};

constexpr Rgb kBars[] = {
	{ 255, 255, 255 }, /* white   */
	{ 255, 255, 0 },   /* yellow  */
	{ 0, 255, 255 },   /* cyan    */
	{ 0, 255, 0 },     /* green   */
	{ 255, 0, 255 },   /* magenta */
	{ 255, 0, 0 },     /* red     */
	{ 0, 0, 255 }      /* blue    */
};

constexpr std::size_t kBarCount = sizeof(kBars) / sizeof(kBars[0]);

} // namespace

TestPattern::TestPattern(std::uint32_t width, std::uint32_t height)
  : width_(width), height_(height),
    pixels_(static_cast<std::size_t>(width) * height * kBytesPerPixel, 0)
{
	render();
}

std::uint32_t TestPattern::width() const
{
	return width_;
}

std::uint32_t TestPattern::height() const
{
	return height_;
}

std::uint32_t TestPattern::bytesPerPixel() const
{
	return kBytesPerPixel;
}

std::uint32_t TestPattern::scanline() const
{
	return width_ * kBytesPerPixel;
}

const std::uint8_t* TestPattern::data() const
{
	return pixels_.data();
}

void TestPattern::render()
{
	const std::uint32_t barsHeight = (height_ * 2) / 3;

	for (std::uint32_t y = 0; y < height_; ++y)
	{
		for (std::uint32_t x = 0; x < width_; ++x)
		{
			Rgb color{ 0, 0, 0 };

			if (y < barsHeight)
			{
				const std::size_t bar = (static_cast<std::size_t>(x) * kBarCount) / width_;
				color = kBars[std::min(bar, kBarCount - 1)];
			}
			else
			{
				/* Grayscale ramp across the lower third. */
				const std::uint8_t gray =
				    static_cast<std::uint8_t>((x * 255u) / (width_ > 1 ? width_ - 1 : 1));
				color = Rgb{ gray, gray, gray };
			}

			/* White frame so the surface bounds are obvious in the client. */
			const bool onBorder = (x < kBorder || y < kBorder || x + kBorder > width_ ||
			                       y + kBorder > height_);
			if (onBorder)
				color = Rgb{ 255, 255, 255 };

			const std::size_t offset =
			    (static_cast<std::size_t>(y) * width_ + x) * kBytesPerPixel;
			pixels_[offset + 0] = color.r;
			pixels_[offset + 1] = color.g;
			pixels_[offset + 2] = color.b;
		}
	}
}

} // namespace qilantep::graphics
