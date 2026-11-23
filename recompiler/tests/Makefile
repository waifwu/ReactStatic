# Differential tests of the lifter (see README.md).
#   make         run the whole suite; oracle results are cached in ../out/tests/oracle_cache
#   make deep    the x87 group with 8x larger transcendental sweeps (MBR_TEST_DEEP=8)
PY := ../.venv/bin/python

.PHONY: check deep
check:
	$(PY) run_tests.py

deep:
	MBR_TEST_DEEP=8 $(PY) run_tests.py --only x87 --out ../out/tests-deep
