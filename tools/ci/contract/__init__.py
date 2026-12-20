"""契约门禁的模块化实现（原 tools/ci/contract_check.py）。"""

from .model import Artifacts, Check, Expected, default_artifacts, load_expected
from .runner import run_checks
from .selftest import SELFTEST_FIXTURES, _selftest

__all__ = [
    "Artifacts",
    "Check",
    "Expected",
    "SELFTEST_FIXTURES",
    "_selftest",
    "default_artifacts",
    "load_expected",
    "run_checks",
]
