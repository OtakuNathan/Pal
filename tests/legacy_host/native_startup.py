"""One cold startup selection, transferable across provisioning/composition."""
from __future__ import annotations

from dataclasses import dataclass
import os
from pathlib import Path
from types import ModuleType

from tests.legacy_host.native_history import NativeHistoryBindings
from tests.legacy_host.native_passive import NativePassiveOwners
from tests.legacy_host.native_persistence import NativePersistenceBindings
from pal.core.native_backend import load_native_extension
from tests.legacy_host.native_profile import NativeCompositionProfile, observe_native_default, require_default_environment
from pal.core.native_prompt_layout import NativePromptLayout
from pal.llm.native_model_service import NativeModelDataContract


@dataclass(frozen=True, slots=True)
class NativeStartupSelection:
    root: Path
    module: ModuleType
    profile: NativeCompositionProfile
    persistence: NativePersistenceBindings
    prompt_layout: NativePromptLayout | None
    history: NativeHistoryBindings
    model_data: NativeModelDataContract | None
    passive: NativePassiveOwners

    @classmethod
    def bind(cls, root: Path, module: ModuleType, profile: NativeCompositionProfile) -> NativeStartupSelection:
        canonical = root.resolve()
        if profile.mode not in {"default", "pilot"}:
            raise RuntimeError("invalid native startup profile mode")
        profile.require_default_subsystems()
        persistence = NativePersistenceBindings.bind(module, canonical, profile)
        if profile.mode == "default" and not profile.prompt_layout:
            raise RuntimeError("native resident requires the prompt layout contract")
        layout = NativePromptLayout(module) if profile.prompt_layout else None
        history = NativeHistoryBindings.bind(module, profile)
        if profile.mode == "default" and not all((profile.model, profile.model_auto,
                                                   profile.model_required, profile.projection, profile.direct)):
            raise RuntimeError("native resident requires the complete model service declaration")
        model_data = (NativeModelDataContract.bind(module, required=profile.mode == "default")
                      if profile.model else None)
        passive = NativePassiveOwners.bind(module, canonical)
        return cls(canonical, module, profile, persistence, layout, history, model_data, passive)

    @classmethod
    def select(cls, root: Path) -> NativeStartupSelection:
        require_default_environment(os.environ)
        module = load_native_extension()
        return cls.bind(root, module, observe_native_default(module, root))
