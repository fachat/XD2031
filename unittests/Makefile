
# Note: "curl" is not included; it does not compile with the current provider API
DIRS=name resolver common drives server firmware xdshell

all:
	@rc=0; for d in $(DIRS); do $(MAKE) --no-print-directory -C $$d || rc=1; done; exit $$rc

# run all directories even if some fail, but return an error in the end
tests:
	@rc=0; for d in $(DIRS); do $(MAKE) --no-print-directory -C $$d tests || rc=1; done; exit $$rc

clean:
	@for d in $(DIRS); do $(MAKE) --no-print-directory -C $$d clean; done

.PHONY: all tests clean
