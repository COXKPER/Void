PYTHON ?= python3
FASM ?= fasm

.PHONY: check sample clean
check:
	$(PYTHON) -c 'import compiler; assert "mov edx, 3" in compiler.compile_source("print(\"Hi\")"); assert "mov edi, 255" in compiler.compile_source("os.exit(255)"); invalid=False; exec("try:\n compiler.compile_source(\"os.execute(1)\")\nexcept ValueError:\n invalid=True"); assert invalid'

sample:
	$(PYTHON) compiler.py sample.lua -o sample.asm
	$(FASM) sample.asm sample.elf

clean:
	rm -f sample.asm sample.elf
