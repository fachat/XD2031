
DIRS=charset file relfiles handler paths

# run all directories even if some fail, but return an error in the end
tests:
	@rc=0; for d in $(DIRS); do $(MAKE) --no-print-directory -C $$d tests || rc=1; done; exit $$rc

.PHONY: tests
