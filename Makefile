prod: LRU.out

LRU.out: LRU.cpp
	g++ -O3 -DNDEBUG $< -o $@

clean: 
	-rm LRU.out
	-rm perf.data*
