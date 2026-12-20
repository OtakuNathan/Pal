"""Host this display independently of the resident and its physical driver."""
from pal.plugins.observer_sidecar import run


def prototype():
    from face_introspection import FaceIntrospectionProvider
    return FaceIntrospectionProvider()


if __name__ == "__main__":
    run(__file__, inspections=("st7789_face_status",), prototype=prototype)
