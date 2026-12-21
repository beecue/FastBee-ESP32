"""Check the complete FBNetworkManager scan method with the shared SDK fixture."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_network_manager_fixed_json as network


class NetworkScanMemoryTests(network.NetworkManagerFixture):
    def test_complete_escaped_2047_reject_2048_empty_then_recover(self):
        self.check("scan-boundaries")

    def test_reserve_and_partial_append_fail_cleanly_then_recover(self):
        self.check("scan-output-oom")

    def test_json_allocation_failure_is_distinct_from_no_results(self):
        self.check("scan-document-recovery")


if __name__ == "__main__":
    unittest.main()
