export module Procedural:Diffusion.Json;

import Core;

// Minimal JSON reader for the two pinned model config files. Not File:AssetParser: these are hash-verified and read as-is.
export namespace Procedural::Diffusion
{
	class JsonValue
	{
	public:
		enum class EType : uint8
		{
			Null,
			Bool,
			Number,
			String,
			Array,
			Object
		};

		EType type = EType::Null;
		bool boolean = false;
		double number = 0.0;
		oc::string str;
		oc::vector<JsonValue> arr;
		// Insertion-ordered; find() is linear.
		oc::vector<oc::pair<oc::string, JsonValue>> obj;

		bool isNull() const { return type == EType::Null; }

		// Member lookup, nullptr when absent. A present-but-null member returns a non-null Null-typed value: the two cases differ.
		const JsonValue* find(oc::string_view key) const;

		double asNumber(double fallback = 0.0) const { return type == EType::Number ? number : fallback; }
		float asFloat(float fallback = 0.0f) const { return type == EType::Number ? (float)number : fallback; }
		int32 asInt(int32 fallback = 0) const { return type == EType::Number ? (int32)number : fallback; }

		// Flatten a numeric array into floats. Returns false if this isn't an array of numbers, or if
		// expectedCount >= 0 and the length disagrees.
		bool asFloatArray(oc::vector<float>& out, int32 expectedCount = -1) const;
		// Flatten an array-of-numeric-arrays (e.g. the [5][64] quantile tables) row-major into `out`.
		bool asFloatArray2D(oc::vector<float>& out, int32 expectedRows, int32 expectedCols) const;

		// Parses `text`. On failure returns false and fills `error` with a message including the offset.
		static bool parse(oc::string_view text, JsonValue& out, oc::string& error);
	};
}
