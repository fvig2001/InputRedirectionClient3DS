// Verbatim excerpt of cc3dsfs source/InputRedirection.cpp (MIT, (c) 2024 Lorenzooone) used as the reference.
static uint32_t clamp_bits(double raw, double original, uint32_t limit) {
	// Matches Rust's saturating `as u32` (negatives and NaN become 0).
	uint32_t v = (std::isnan(raw) || raw < 0.0) ? 0 : (raw >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)raw);
	if(v >= limit)
		return (original < 0.0) ? 0x000 : limit;
	return v;
}

// X in bits 0-11, Y in bits 12-23. Center = 0x800.
uint32_t encode_circle_pad(float x, float y, bool invert_y) {
	const double CPAD_BOUND = 0x5D0;
	double lx = x;
	double ly = invert_y ? -(double)y : (double)y;
	if((lx == 0.0) && (ly == 0.0))
		return 0x7FF7FF;
	uint32_t ux = clamp_bits((lx * CPAD_BOUND) + 0x800, lx, 0xFFF);
	uint32_t uy = clamp_bits((ly * CPAD_BOUND) + 0x800, ly, 0xFFF);
	return (uy << 12) | ux;
}

// C-stick with 45 degree rotation ("thanks, Nintendo"), IR buttons and the 0x81 magic byte.
uint32_t encode_cpp(float x, float y, bool invert_y, uint32_t ir_buttons) {
	const double CPP_BOUND = 0x7F;
	const double SQRT1_2 = 0.70710678118654752440;
	double rx = x;
	double ry = invert_y ? -(double)y : (double)y;
	if((rx == 0.0) && (ry == 0.0) && (ir_buttons == 0))
		return 0x80800081;
	uint32_t ux = clamp_bits((SQRT1_2 * (rx + ry) * CPP_BOUND) + 0x80, rx, 0xFF);
	uint32_t uy = clamp_bits((SQRT1_2 * (ry - rx) * CPP_BOUND) + 0x80, ry, 0xFF);
	return (uy << 24) | (ux << 16) | (ir_buttons << 8) | 0x81;
}

// Bit 24 = pressed, bits 12-23 = Y (12-bit), bits 0-11 = X (12-bit).
uint32_t encode_touch(int x, int y, bool pressed) {
	if(!pressed)
		return 0x2000000;
	uint32_t cx = (uint32_t)std::min(std::max(x, 0), TOUCH_SCREEN_WIDTH);
	uint32_t cy = (uint32_t)std::min(std::max(y, 0), TOUCH_SCREEN_HEIGHT);
	uint32_t tx = (0xFFFu * cx) / TOUCH_SCREEN_WIDTH;
	uint32_t ty = (0xFFFu * cy) / TOUCH_SCREEN_HEIGHT;
	return (1u << 24) | (ty << 12) | tx;
}
