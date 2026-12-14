"""Drive one explicitly selected checkout through its real CLI in isolation.

Fixture provisioning and the transitional mixed-native launch are explicit
private comparison paths. The legacy service and both clients use pal.main.
"""
from __future__ import annotations

import os
from pathlib import Path
import sys
from urllib.parse import urlsplit


def main() -> int:
    source, artifact, runtime, mode, *args = sys.argv[1:]
    source_path = (Path(source).resolve() / ("python" if (Path(source).resolve() / "python/pal").is_dir() else "src")).resolve()
    sys.path.insert(0, str(source_path))
    if artifact != "-":
        sys.path.insert(1, str(Path(artifact).resolve()))
    import pal

    if not Path(pal.__file__).resolve().is_relative_to(source_path):
        raise RuntimeError("selected Pal checkout was not imported")
    if artifact != "-":
        import _pal_native_resident
        if not Path(_pal_native_resident.__file__).resolve().is_relative_to(Path(artifact).resolve()):
            raise RuntimeError("selected native artifact was not imported")

    root = Path(runtime).resolve()
    if Path(os.environ["PAL_HOME"]).resolve() != root:
        raise RuntimeError("private runtime root is required")
    if mode == "prepare":
        from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
        from pal.wizard import WizardService

        base_url = args[0]
        address = urlsplit(base_url)
        if address.scheme != "http" or address.hostname != "127.0.0.1" or not address.port:
            raise ValueError("oracle provider must be an explicit local fixture")
        provisioned = WizardService().provision_stub_runtime(root)
        repo = LLMEndpointRepository()
        for endpoint in repo.list_enabled():
            endpoint.enabled = False
            endpoint.save()
        sources = [("openai", "gpt-6.2-sol", "openai_response")]
        if "matrix" in args[1:]:
            sources += [("anthropic", "claude-opus-5.5", "anthropic_messages"),
                        ("zai", "glm-5.4", "openai_completion"),
                        ("google", "gemini-4-carbon", "gemini_interactions")]
        # Exercise above/below fallback and an endpoint with no declared limit.
        limits = {"openai": 8192, "anthropic": 3072, "zai": 6144, "google": None}
        for provider, model, shape in sources:
            capabilities = {"prompt_cache": {"enabled": False}}
            if "release" in args[1:]:
                # Installed residents require an explicit trusted image declaration.
                capabilities["native_model"] = {
                    "assembly": "default_assembly", "common_strategy": "common_strategies",
                    "replay_contract": f"fixture:{shape}", "options": {},
                }
            if shape == "gemini_interactions":
                capabilities["continuation_mode"] = "full"
            repo.upsert(endpoint_id=f"{provider}-{model}", provider=provider, model_id=model,
                display_name=model, wire_shape=shape, transport="http", base_url=base_url,
                auth_kind="api_key_ref", credential_ref="PAL_ORACLE_FIXTURE_KEY", context_window=200_000,
                max_output_tokens=limits[provider], thinking_levels_blob=(["low", "high", "max"] if provider == "zai" else ["low", "medium", "high"]), default_thinking_level="low",
                supports_tools=True, supports_streaming=shape == "openai_response", supports_vision=False,
                input_modalities_blob=["text"], output_modalities_blob=["text"], priority=0, enabled=True,
                capabilities_blob=capabilities)
        RuntimeSettingRepository().set_active_llm_endpoint_id("openai-gpt-6.2-sol")
        provisioned.database.close()
        return 0

    if mode == "run" and artifact != "-":
        # The old mixed-native host is retained only as an explicit
        # differential fixture. Never route the public native CLI here.
        if args != ["--native-core"]:
            raise ValueError("explicit private mixed-native launch is required")
        import asyncio
        from pal.core.native_backend import load_native_extension
        sys.path.insert(0, str(source_path.parent))
        from tests.legacy_host.native_foreground import run_foreground
        from pal.foundation.service_logging import NativeServiceLogRedactor, configure_process_logging
        from pal.packages.process import runtime_lease
        from tests.legacy_runtime_app import build_runtime_app

        native = load_native_extension()

        async def start() -> int:
            configure_process_logging(component="pal", redactor=NativeServiceLogRedactor(native))
            with runtime_lease(root):
                app = build_runtime_app(root, native_core=True)
                await app.run()
            return 0

        if "make_foreground" in native.__dict__:
            return run_foreground(native, start)
        return asyncio.run(start())

    from pal.main import main as cli
    if mode not in {"run", "client"}:
        raise ValueError("unknown fixture operation")
    sys.argv = ["pal", mode, "--runtime-root", str(root), *args]
    return cli()


if __name__ == "__main__":
    raise SystemExit(main())
