"""Stage the actual plugin images without loading the resident host."""
import os
from pathlib import Path
import shutil

import pytest


@pytest.fixture
def dreaming_image(tmp_path, monkeypatch):
    from pal import native_launch
    from pal.plugins_builtin.dreaming import image
    prefix = tmp_path / "prefix"
    source = os.environ.get("PAL_NATIVE_RELEASE_TEST_PREFIX")
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not (source or build):
        pytest.skip("requires the native Dreaming image")
    bundle = Path(source) / "lib/pal-native" if source else Path(build)
    target = prefix / "lib/pal-native"
    target.mkdir(parents=True)
    for name in ("dreaming.so", "_pal_dreaming.so", "vec0.so", "sqlite_vec_l3.so"):
        shutil.copyfile(bundle / name, target / name)
    for library in bundle.glob("libpal_native_ir.*"):
        if library.is_file() and not library.is_symlink():
            shutil.copyfile(library, target / library.name)
    monkeypatch.setattr(image, "installed_executable", lambda: prefix / "bin/pal-native")
    monkeypatch.setattr(native_launch, "installed_executable", lambda: prefix / "bin/pal-native")
    return image.DreamingImage, target


@pytest.fixture
def attempt_image(dreaming_image):
    image = dreaming_image[0]()
    try:
        yield image
    finally:
        image.close()
