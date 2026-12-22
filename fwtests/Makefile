
# Note: "tcp" is not included, as it needs internet access
DIRS=base paths dir files relfiles cmds blockcmd os9tests dualdrives

# run all directories even if some fail, but return an error in the end
tests:
	@rc=0; for d in $(DIRS); do $(MAKE) --no-print-directory -C $$d tests || rc=1; done; exit $$rc

.PHONY: tests
