# RTL tests (cocotb)

One `test_<module>_cocotb.py` per module of `rtl/`, registered in `sim/CMakeLists.txt`. `axil_bfm.py` has the
AXI4-Lite models. They need the pio2 submodule: `git submodule update --init --recursive rtl/pio`.

```bash
source ~/.tools/oss-cad-suite/environment
python3 tools/run_cocotb.py                 # all
python3 tools/run_cocotb.py --only router   # some
```
