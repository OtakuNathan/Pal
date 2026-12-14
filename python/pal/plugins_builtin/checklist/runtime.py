
from typing import Callable, cast

from pal.plugins.contracts import PluginBuildContext
from pal.checklist import ChecklistService, register_with_core


class ChecklistPlugin:
    plugin_id = "checklist"
    version = "1.0.0"

    def __init__(self, factory: Callable[[], ChecklistService] = ChecklistService):
        self._factory = factory

    def start(self, scope):
        return register_with_core(scope.context, self._factory())


def build_plugin(context: PluginBuildContext) -> ChecklistPlugin:
    factory = context.services.get("checklist_state_factory", ChecklistService)
    if not callable(factory):
        raise TypeError("invalid checklist state factory")
    return ChecklistPlugin(cast(Callable[[], ChecklistService], factory))
