"""Storage for stand-alone UI fixtures with manually populated, copyable cards.

The real arena and lifetime are exercised in test_screen_snapshot_cache.py and
the native manager. These tests build scenes without loading a layout file.
"""


def scene_types(header):
    return """template <typename T, size_t N>
using ScreenPanelSlice = std::array<T, N>;
struct ScreenPanelStorage { size_t bytes = 0; };
""" + header[header.index("enum class ScreenCardKind"):header.index("struct ScreenPanelSnapshotCache;")]
