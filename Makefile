GCC = nspire-gcc
LD = nspire-ld
GENZEHN = genzehn

GCCFLAGS = -Wall -Wextra -Os -fPIE -fno-exceptions
LDFLAGS =
ZEHNFLAGS = --name "LockScreen" --uses-lcd-blit true

OBJS = src/main.o
EXE = lockscreen.tns

all: $(EXE)

%.o: %.c
	$(GCC) $(GCCFLAGS) -c $< -o $@

lockscreen.elf: $(OBJS)
	$(LD) $^ -o $@ $(LDFLAGS)

lockscreen.tns.zehn: lockscreen.elf
	$(GENZEHN) --input $^ --output $@ $(ZEHNFLAGS)

$(EXE): lockscreen.tns.zehn
	make-prg $^ $@

clean:
	rm -f src/*.o lockscreen.elf lockscreen.tns.zehn $(EXE)
