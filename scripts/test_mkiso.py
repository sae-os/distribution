"""Resolver tests. Run with python3 scripts/test_mkiso.py."""

from pathlib import Path
import tempfile
import unittest

import mkiso


class Selection(unittest.TestCase):
    def setUp(self):
        self.ports = mkiso.catalogue()

    def test_profiles_round_trip(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "saved.toml"
            for profile in mkiso.PROFILES.glob("*.toml"):
                selected = mkiso.load(profile)
                mkiso.save(path, selected)
                restored = mkiso.load(path)
                self.assertEqual(selected, restored)
                mkiso.resolve(self.ports, restored["ports"], restored["session"])

    def test_build_prerequisites_do_not_force_sway(self):
        required = mkiso.resolve(self.ports, ["hyprland"], "console")
        self.assertIn("foot", required)
        self.assertIn("libc", required)
        self.assertNotIn("sway", required)
        self.assertNotIn("grim", required)
        self.assertEqual(required["foot"], ["hyprland"])

    def test_shared_dependency_retained(self):
        both = mkiso.resolve(self.ports, ["sway", "hyprland"], "console")
        self.assertEqual(set(both["foot"]), {"sway", "hyprland"})
        one = mkiso.resolve(self.ports, [], "sway")
        self.assertIn("foot", one)
        self.assertNotIn("polaris", one)
        self.assertEqual(mkiso.resolve(self.ports, [], "console"), {})

    def test_missing_and_cyclic_dependencies(self):
        with self.assertRaisesRegex(ValueError, "missing port"):
            mkiso.resolve(self.ports, ["missing"], "console")
        with self.assertRaisesRegex(ValueError, "a -> b -> a"):
            mkiso.resolve(
                {"a": {"requires": ["b"]}, "b": {"requires": ["a"]}}, ["a"], "console"
            )

    def test_conflicts_and_invalid_destinations(self):
        payload = mkiso.Payload()
        payload.add(__file__, "/bin/test")
        payload.add(__file__, "/bin/test")
        with self.assertRaisesRegex(ValueError, "conflict"):
            payload.add(mkiso.__file__, "/bin/test")
        with self.assertRaisesRegex(ValueError, "invalid destination"):
            payload.add(__file__, "/../escape")


if __name__ == "__main__":
    unittest.main()
