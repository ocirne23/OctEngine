module;

// dml_provider_factory.h pulls in Windows.h: NOMINMAX is required, or the min/max macros collide with the standard library.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <onnxruntime/onnxruntime_cxx_api.h>
#ifdef _MSC_VER
#include <onnxruntime/dml_provider_factory.h>
#include <comdef.h>
#endif

module Procedural;

import Core;
import File; // disk access goes through FileSystem
import Core.Log;
import :Diffusion.Onnx;

namespace Procedural::Diffusion
{
#ifdef _MSC_VER
	constexpr const char* c_gpuProvider = "DirectML";
#else
	constexpr const char* c_gpuProvider = "CUDA";
#endif

	namespace
	{
		// Process-wide singleton, constructed on first use; never destroyed on Windows.
		//
		// ERROR, not WARNING: ORT logs to stdout, bypassing Core.Log, and WARNING prints an unactionable per-session message.
		// A DirectML attach that fails throws and is reported in load().
#ifdef _MSC_VER
		Ort::Env& ortEnv()
		{
			static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "OctEngine.Diffusion");
			return env;
		}
#else
		// Linux: namespace scope, so releaseEnvironment() can destroy it before exit (see TerrainGenV3::shutdownInference).
		oc::optional<Ort::Env> g_ortEnv;
		Ort::Env& ortEnv()
		{
			if (!g_ortEnv)
				g_ortEnv.emplace(ORT_LOGGING_LEVEL_ERROR, "OctEngine.Diffusion");
			return *g_ortEnv;
		}
#endif

		std::mutex g_providerMutex;
		oc::string g_resolvedProvider;

		void setResolvedProviderOnce(oc::string_view p)
		{
			std::lock_guard<std::mutex> lk(g_providerMutex);
			if (!g_resolvedProvider.empty())
				return;
			g_resolvedProvider.assign(p.data(), p.size());
			Log::info(oc::format("[Diffusion] inference provider: {}", g_resolvedProvider));
		}

		// ORT's Windows API takes a wide path; the engine speaks UTF-8 strings everywhere.
#ifndef _MSC_VER
		oc::string widenPath(const oc::string& path)
		{
			return FileSystem::resolve(path);
		}
#else
		oc::wstring widenPath(const oc::string& path)
		{
			const oc::string p = FileSystem::resolve(path);
			const int len = MultiByteToWideChar(CP_UTF8, 0, p.c_str(), (int)p.size(), nullptr, 0);
			oc::wstring wide((size_t)oc::max(len, 0), L' ');
			if (len > 0)
				MultiByteToWideChar(CP_UTF8, 0, p.c_str(), (int)p.size(), wide.data(), len);
			return wide;
		}
#endif
	}

	struct OnnxModel::Impl
	{
		oc::optional<Ort::Session> session;
		oc::string name;
		oc::vector<oc::string> outputNames; // owned: GetOutputNameAllocated's buffer is transient

		oc::atomic<uint64> calls{ 0 };
		oc::atomic<uint64> batchItems{ 0 };
		oc::atomic<uint64> totalNs{ 0 };
	};

	OnnxModel::RunStats OnnxModel::stats() const
	{
		RunStats s;
		s.calls = m_impl->calls.load(oc::memory_order_relaxed);
		s.batchItems = m_impl->batchItems.load(oc::memory_order_relaxed);
		s.totalMs = (double)m_impl->totalNs.load(oc::memory_order_relaxed) / 1e6;
		return s;
	}

	void OnnxModel::resetStats()
	{
		m_impl->calls.store(0, oc::memory_order_relaxed);
		m_impl->batchItems.store(0, oc::memory_order_relaxed);
		m_impl->totalNs.store(0, oc::memory_order_relaxed);
	}

	OnnxModel::OnnxModel() : m_impl(oc::make_unique<Impl>()) {}
	OnnxModel::~OnnxModel() = default;

	void OnnxModel::releaseEnvironment()
	{
#ifndef _MSC_VER
		g_ortEnv.reset();
#endif
	}

	bool OnnxModel::isValid() const
	{
		return m_impl && m_impl->session.has_value();
	}

	oc::string_view OnnxModel::resolvedProvider()
	{
		std::lock_guard<std::mutex> lk(g_providerMutex);
		return g_resolvedProvider;
	}

	bool OnnxModel::load(const oc::string& modelPath, oc::string_view name, EInferenceDevice device)
	{
		m_impl->name.assign(name.data(), name.size());

		if (!FileSystem::exists(modelPath))
		{
			Log::error(oc::format("[Diffusion] model '{}' not found at {}", name, modelPath));
			return false;
		}

		try
		{
			Ort::SessionOptions opts;
			opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);

			bool dml = false;
			if (device != EInferenceDevice::Cpu)
			{
#ifdef _MSC_VER
				// DirectML requires both: the C++ API does not set them, and session creation fails without.
				opts.DisableMemPattern();
				opts.SetExecutionMode(ORT_PARALLEL);
#else
				// CUDA: sequential. The provider runs on one stream; the parallel executor would only add threads.
				opts.SetExecutionMode(ORT_SEQUENTIAL);
#endif
				try
				{
#ifdef _MSC_VER
					Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(opts, 0));
					dml = true;
#else
					// Linux: CUDA stands in for DirectML (`dml` = the GPU provider). The Env must exist first: it registers the logger.
					(void)ortEnv();
					// Keep these: the defaults exhausted the renderer's shared VRAM on an 8 GB GPU.
					Ort::CUDAProviderOptions cuda;
					cuda.Update({
						{ "device_id", "0" },
						{ "arena_extend_strategy", "kSameAsRequested" },
						{ "cudnn_conv_algo_search", "HEURISTIC" },
						{ "cudnn_conv_use_max_workspace", "0" },
					});
					opts.AppendExecutionProvider_CUDA_V2(*cuda);
					dml = true;
#endif
				}
				catch (const Ort::Exception& e)
				{
					if (device == EInferenceDevice::Gpu)
					{
						Log::error(oc::format("[Diffusion] {} requested but unavailable: {}", c_gpuProvider, e.what()));
						return false;
					}
					Log::warning(oc::format("[Diffusion] {} unavailable ({}), falling back to CPU. "
					                         "Inference will be very slow.", c_gpuProvider, e.what()));
				}
			}
			setResolvedProviderOnce(dml ? c_gpuProvider : "CPU");

			const auto t0 = Clock::now();
			m_impl->session.emplace(ortEnv(), widenPath(modelPath).c_str(), opts);
			const auto t1 = Clock::now();

			Ort::AllocatorWithDefaultOptions alloc;
			const size_t nOut = m_impl->session->GetOutputCount();
			m_impl->outputNames.clear();
			for (size_t i = 0; i < nOut; i++)
				m_impl->outputNames.push_back(m_impl->session->GetOutputNameAllocated(i, alloc).get());

			Log::info(oc::format("[Diffusion] loaded '{}' in {} ms",
			                      name,
			                      std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count()));
			return true;
		}
		catch (const Ort::Exception& e)
		{
			Log::error(oc::format("[Diffusion] failed to load model '{}': {}", name, e.what()));
			m_impl->session.reset();
			return false;
		}
	}

	bool OnnxModel::run(oc::span<const OnnxInput> inputs, oc::vector<float>& out)
	{
		if (!isValid())
			return false;

		const auto t0 = Clock::now();
		try
		{
			const Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeCPU);

			oc::vector<const char*> names;
			oc::vector<Ort::Value> values;
			names.reserve(inputs.size());
			values.reserve(inputs.size());
			for (const OnnxInput& in : inputs)
			{
				// ORT's CreateTensor wants a mutable pointer but does not write through it.
				values.push_back(Ort::Value::CreateTensor<float>(
					mem, const_cast<float*>(in.data.data()), in.data.size(),
					in.shape.data(), in.shape.size()));
				names.push_back(in.name);
			}

			const char* outName = m_impl->outputNames[0].c_str();
#ifdef _MSC_VER
			Ort::RunOptions runOptions{ nullptr };
#else
			// Shrink the arena after each run, or the base stage's peak stays allocated for the decoder and renderer.
			Ort::RunOptions runOptions;
			runOptions.AddConfigEntry("memory.enable_memory_arena_shrinkage", "gpu:0");
#endif
			std::vector<Ort::Value> results = m_impl->session->Run( // ORT's Run returns this type.
				runOptions, names.data(), values.data(), values.size(), &outName, 1);

			const Ort::Value& r = results[0];
			const size_t count = r.GetTensorTypeAndShapeInfo().GetElementCount();
			const float* src = r.GetTensorData<float>();
			// Copy before `results` dies: the buffer belongs to the Ort::Value.
			out.assign(src, src + count);

			m_impl->calls.fetch_add(1, oc::memory_order_relaxed);
			if (!inputs.empty() && !inputs[0].shape.empty())
				m_impl->batchItems.fetch_add((uint64)inputs[0].shape[0], oc::memory_order_relaxed);
			m_impl->totalNs.fetch_add(
				(uint64)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count(),
				oc::memory_order_relaxed);
			return true;
		}
		catch (const Ort::Exception& e)
		{
			Log::error(oc::format("[Diffusion] inference failed on '{}': {}", m_impl->name, e.what()));
			return false;
		}
	}
}
