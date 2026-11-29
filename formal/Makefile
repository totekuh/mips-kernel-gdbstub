.PHONY: all spin cbmc clean

all:
	python3 run_formal.py

spin:
	python3 run_formal.py --spin-only

cbmc:
	python3 run_formal.py --cbmc-only

clean:
	rm -f pan.* *.trail
