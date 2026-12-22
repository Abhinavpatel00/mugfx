CC      ?= cc
CORE_SRC := mood.c body.c world.c slime.c quest.c pedia.c save.c app.c
LIBS    := -lm
BIN_DIR := build

.PHONY: test test-stage1 test-sim test-c99 test-ubsan shot-stats clean

test: test-stage1 test-sim shot-stats

test-stage1: $(BIN_DIR)/test_stage1
	./$(BIN_DIR)/test_stage1

test-sim: $(BIN_DIR)/test_sim
	./$(BIN_DIR)/test_sim

test-c99: $(CORE_SRC) test_stage1.c test_sim.c tools/shot_stats.c | $(BIN_DIR)
	$(CC) -std=c99 -O2 -Wall -Wextra -Werror -fno-strict-aliasing $(CORE_SRC) test_stage1.c -o $(BIN_DIR)/test_stage1_c99 $(LIBS)
	$(CC) -std=c99 -O2 -Wall -Wextra -Werror -fno-strict-aliasing $(CORE_SRC) tools/shot_stats.c test_sim.c -o $(BIN_DIR)/test_sim_c99 $(LIBS)
	./$(BIN_DIR)/test_stage1_c99
	./$(BIN_DIR)/test_sim_c99

test-ubsan: $(CORE_SRC) test_stage1.c test_sim.c tools/shot_stats.c | $(BIN_DIR)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-omit-frame-pointer $(CORE_SRC) test_stage1.c -o $(BIN_DIR)/test_stage1_ubsan $(LIBS)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-omit-frame-pointer $(CORE_SRC) tools/shot_stats.c test_sim.c -o $(BIN_DIR)/test_sim_ubsan $(LIBS)
	./$(BIN_DIR)/test_stage1_ubsan
	./$(BIN_DIR)/test_sim_ubsan

shot-stats: $(BIN_DIR)/shot_stats

$(BIN_DIR)/test_stage1: $(CORE_SRC) test_stage1.c | $(BIN_DIR)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror $(CORE_SRC) test_stage1.c -o $@ $(LIBS)

$(BIN_DIR)/test_sim: $(CORE_SRC) tools/shot_stats.c test_sim.c | $(BIN_DIR)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror $(CORE_SRC) tools/shot_stats.c test_sim.c -o $@ $(LIBS)

$(BIN_DIR)/shot_stats: tools/shot_stats.c tools/shot_stats.h | $(BIN_DIR)
	$(CC) -std=c11 -O2 -DKV_SHOT_STATS_MAIN tools/shot_stats.c -o $@ $(LIBS)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

clean:
	rm -rf $(BIN_DIR)
