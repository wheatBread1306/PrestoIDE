# PrestoIDE の同梱プラグイン python: debugpy のアダプターを標準入出力で動かす。
# python-launch.exe が見つけた Python で起動される。デバッグ対象も、アダプターと同じ Python で動く。
import os
import runpy
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "lib"))
runpy.run_module("debugpy.adapter", run_name="__main__", alter_sys=True)
