export module Audio;

// miniaudio and Steam Audio stay private: buffers and sources are RAII handles over opaque uint64 values.

export import :Types;
export import :Buffer;
export import :Source;
export import :System;
