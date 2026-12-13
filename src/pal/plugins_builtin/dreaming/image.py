"""The service generation owns one independently releasable Dreaming image."""
from importlib.util import module_from_spec, spec_from_file_location
import json

from pal.memory.dreaming.clustering import Cluster
from pal.memory.dreaming.contracts import ClusterResult
from pal.native_launch import installed_executable


class DreamingImage:
    def __init__(self) -> None:
        image = installed_executable().parent.parent / "lib/pal-native/_pal_dreaming.so"
        if image.is_symlink() or image.parent.is_symlink() or image.parent.parent.is_symlink() or not image.is_file():
            raise ImportError("Missing installed Dreaming loader")
        spec = spec_from_file_location("_pal_dreaming", image)
        if spec is None or spec.loader is None:
            raise ImportError("Cannot load Dreaming loader")
        module = module_from_spec(spec)
        spec.loader.exec_module(module)
        self._invoke = module.open_image()

    def close(self) -> None:
        self._invoke(0, "")

    def validate(self, cluster: Cluster, result: ClusterResult) -> None:
        self._invoke(1, self._request(cluster, result))

    def classify(self, cluster: Cluster) -> str:
        return self._invoke(2, self._request(cluster, None))

    @staticmethod
    def _request(cluster: Cluster, result: ClusterResult | None) -> str:
        return json.dumps({"cluster": {"cluster_id": cluster.cluster_id, "kind": cluster.kind,
                                      "members": cluster.members},
                           "result": result.model_dump() if result else None}, ensure_ascii=False, allow_nan=False)
