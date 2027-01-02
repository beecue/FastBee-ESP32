"""Exercise real PM startup, rollback and teardown with the robot LEDC guards."""
from test.unit.test_ledc_resource_lifecycle import LedcFixture


class RobotServoStartupTests(LedcFixture):
    chassis = True

    def test_release_timer_failure(self):
        self.run_case('timer')

    def test_failed_detach_blocks_restart(self):
        self.run_case('retire')

    def test_replacement_cannot_be_muted_or_detached(self):
        for case in ('servo-owner', 'buzzer-owner'):
            with self.subTest(case=case):
                self.run_case(case)
