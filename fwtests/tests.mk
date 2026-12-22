# Common rules for the test directories. Set SCRIPTS before including this.
#
# Runs all scripts even if some of them fail, but returns an error in the end
# if any of them did.

tests:
	@rc=0; for s in $(SCRIPTS); do						\
		echo "== $(notdir $(CURDIR))/$$s"; bash ./$$s -qq || rc=1;		\
	done; exit $$rc

.PHONY: tests
