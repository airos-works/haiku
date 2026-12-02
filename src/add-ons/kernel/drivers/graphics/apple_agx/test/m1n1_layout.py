# Copyright 2026, air/OS. All rights reserved.
# Distributed under the terms of the MIT License.
#
# Prints the layout of m1n1's model of the GPU firmware's structures for
# firmware 13.5 on a G13 (proxyclient/m1n1/fw/agx, MIT): "class size", then
# "  field offset size" for each field whose offset the model knows.
#   python3 m1n1_layout.py <m1n1's proxyclient directory>
import importlib
import inspect
import os
import sys

sys.path.insert(0, sys.argv[1])
os.environ["AGX_FWVER"] = "V13_5"
os.environ["AGX_GPU"] = "G13"
from m1n1.constructutils import ConstructClass

for module in ("m1n1.fw.agx.initdata", "m1n1.fw.agx.channels",
		"m1n1.fw.agx.cmdqueue", "m1n1.fw.agx.microsequence"):
	m = importlib.import_module(module)
	for name, cls in sorted(vars(m).items()):
		if not (inspect.isclass(cls) and issubclass(cls, ConstructClass)
				and cls.__module__ == module and hasattr(cls, "subcon")):
			continue
		try:
			size = cls.sizeof()
		except Exception:
			size = -1
		print(name, size)
		for field, (offset, fsize) in cls._off.items():
			if offset >= 0:
				print("  %s %d %d" % (field, offset,
					fsize if fsize is not None else -1))
