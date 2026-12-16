export module Procedural:Diffusion.Onnx;

import Core;

// ONNX Runtime wrapper. ORT stays behind a pimpl: no onnxruntime header in any .ixx. ORT throws; every throw is caught
// here and logged, since the engine is exception-free.
export namespace Procedural::Diffusion
{
	enum class EInferenceDevice : uint8
	{
		Gpu,  // DirectML, or hard-fail (so a silent CPU fallback can't quietly tank the frame rate)
		Cpu,  // CPU only
		Auto  // DirectML if available, else CPU
	};

	// One named model input. `data` is not retained: ORT copies it during run().
	struct OnnxInput
	{
		const char* name = nullptr;
		oc::span<const float> data;
		oc::span<const int64> shape;
	};

	class OnnxModel
	{
	public:
		OnnxModel();
		~OnnxModel();
		OnnxModel(const OnnxModel&) = delete;
		OnnxModel& operator=(const OnnxModel&) = delete;

		// Creates the session. Returns false (and logs) on failure. `name` is for diagnostics only.
		bool load(const oc::string& modelPath, oc::string_view name, EInferenceDevice device);
		bool isValid() const;
		// Linux: destroys the process-wide ORT environment. Only with no model loaded; the next load() creates a new one. Windows: no-op.
		static void releaseEnvironment();

		// Runs the model and copies OUTPUT 0 into `out`. Safe to call concurrently on one instance.
		bool run(oc::span<const OnnxInput> inputs, oc::vector<float>& out);

		// Accumulated inference cost. batchItems counts the leading dimension of input "x".
		struct RunStats
		{
			uint64 calls = 0;
			uint64 batchItems = 0;
			double totalMs = 0.0;
		};
		RunStats stats() const;
		void resetStats();

		// "DirectML" / "CPU" / "" before any model has loaded. Reported once per process.
		static oc::string_view resolvedProvider();

	private:
		struct Impl;
		oc::unique_ptr<Impl> m_impl;
	};
}
