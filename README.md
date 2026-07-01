# Demand Paging with LRU Replacement

This was originally a lab assignment for our OS course that was suppposed to simulate and report statistics on memory access during a Gaussian Blur operation with varying radii and buffer sizes. I decided to actually perform the blur rather than just simulate it.

| input | output |
| ----- | ------ |
| ![forest](./assets/1000x665_forest.png) | ![forest blut](./assets/forest_blur.png)
| ![miku](./assets/1920x1080_miku.png) | ![miku blur](./assets/miku_blur.png)
| ![galaxy](./assets/1920x1280_galaxy.png) | ![miku blur](./assets/galaxy_blur.png)

## Usage

The single [`LRU.cpp`](./LRU.cpp) file is required and an image to go with it. The image must be in the [PPM P6](https://en.wikipedia.org/wiki/Netpbm) format. Sample images are provided in [`assets/`](./assets/). To convert them to `.ppm` do the following

```bash
ffmpeg -i ./assets/1920x1080_miku.png infile.ppm
```

To compile from source and run the program you can run the below command

```bash
g++ LRU.cpp -o LRU
./LRU -k 5 f 32 -s 3 infile.ppm
```

The result will be stored back as `.ppm` which you can view with image viewer that supports it, for example [sxiv](https://wiki.archlinux.org/title/Sxiv) or you can just convert it back to `.png`

```c
usage: ./LRU [options]... [file]
          -k  gaussian blur radius
          -f   number of frames allowed in LRU buffer
          -s   memory storage scheme to choose:
               1 = Three static arrays
               2 = One static array of chars
               3 = One static array of structs
               4 = Three dynamic arrays
               5 = One dynamic array of char
               6 = One dynamic array of struct
          file the input file to blur in ppm p6 formar
```

## Statistics 

```c
❯ ./LRU.out -k 5 -f 4096 -s 1 forest.ppm
[  0.000000] k = 5 f = 4096
[  0.000038] forest.ppm filetype: P6 | 1000x665 (255)
[  0.004637] image file converted to raw vector
[  0.013879] Loaded image into scheme layout
[  0.717203] Scheme 1:
[  0.717221] Total number of memory accesses: 162721878
[  0.717225] Total number of page faults:     975
[  0.717228] Page fault rate (percentage):    0.000599
[  0.717231] Total memory access time:        26.022187800
```

Everything is fairly straightforward except for the total memory access time. Our assignment told us to estimate the cost of each operation assuming the 
- **Page Fault Penalty** to be *10ms*
- **Memory access time** to be *100ns*

And that is what the numbers report.

Repeating a few times shows a pattern

![graph](./assets/figure1.png)

Buffer size has an interesting relationship with page fault percentage. Smaller buffers lead to significantly more page faults, which are very expensive and kill our running time. But after a threshold buffer size is crossed, our page faults drop to almost nothing. 

## Architecture

Our assignment consisted of implementing our own 
1. LRU Buffer as a doubly linked list
1. PageTable with a mapping from `page_id` to the frame pointer
1. 6 differing memory storage schemes/layouts to compare across

![schemes](./assets/schemes.png)

### LRU Buffer

```c
/* one frame stored in physical memory */
typedef struct frame_t {
  int page_id;
  struct frame_t *next;
  struct frame_t *prev;
  array<uint8_t, PAGE_SIZE> data;
} frame_t;
```

```c
class LRUBuffer {
private:
  frame_t *head{nullptr};
  frame_t *tail{nullptr};
  uint64_t frames_used{0};
  const uint64_t frames_available;

  /* move frame to top of list */
  void promote(frame_t *frame);
  /* return one byte from frame */
  uint8_t read(frame_t *f, size_t offset) const;
  /* add frame to list */
  frame_t *push(int page_id, array<uint8_t, PAGE_SIZE> data);
  /* remove frame from list */
  frame_t *pop();

public:
  uint64_t mem_access{0};

  LRUBuffer(const int f) : frames_available(f) {}

  /* fetch a byte from the structure, promoting it in the process */
  uint8_t fetch(frame_t *frame, size_t offset);
  /* update a value in the structure */
  frame_t *write(uint8_t val, frame_t *frame, size_t offset);
  /* insert a new frame in the list */
  frame_t *insert(int page_id, array<uint8_t, PAGE_SIZE> data, PageTable *pt);

  ~LRUBuffer();
  LRUBuffer(const LRUBuffer &) = delete;
  LRUBuffer &operator=(const LRUBuffer &) = delete;
};
```

### The Page Table

```c
class PageTable {
private:
  vector<frame_t *> table;

public:
  uint64_t page_faults{0};

  PageTable(int max_pages) : table(max_pages, nullptr) {}

  /* return frame on success or null on failure */
  frame_t *find(int page_id);
  /* insert page entry in table when loaded from physical memory */
  void insert(int page_id, frame_t *f) { table[page_id] = f; }
  /* remove entry from table when least recently used frame is evicted from
   * buffer */
  void remove(frame_t *f) { table[f->page_id] = nullptr; }
};
```

The choice of making the table a `vector<>()` was very conscious. It was originally an `unordered_map<>()` and some profiling with `perf` found that all hashmap operations were a major bottleneck for the program. It would take around 10 minutes to blur a 1920x1080 image with all 6 schemes.

Shifting to a `vector` has led to speedups by nearly *50-60%*

### Storage Schemes

```c
class PhysicalMemory {
protected:
  // internal structures
  LRUBuffer lru;
  PageTable pagetable;
  // ppm header data
  int width;
  int height;
  int maxval;
  // actual file data and helpful pointers
  vector<uint8_t> data;
  size_t in_image_base;
  size_t out_image_base;
  size_t total_size;
  /* load image into the layout defined by the scheme */
  virtual void load_image(const vector<uint8_t> &raw) = 0;

public:
  // file interfacing methods
  /* save image by translating from the scheme back to ppm */
  virtual void save_image(filesystem::path path) const = 0;

  // mem accesses (translate addr of pixel i, j)
  virtual array<uint64_t, 3> read_addr(int i, int j) = 0;
  virtual array<uint64_t, 3> write_addr(int i, int j) = 0;
  virtual void print_stats(const string &str) const;

  /* just a helper to fill up a pixel with the 3 channel values */
  void fetch_pixel(array<uint64_t, 3> &avg, int row, int col);
  void write_pixel(array<uint64_t, 3> &avg, int i, int j);

  PhysicalMemory(int f, int w, int h, int m);
  virtual ~PhysicalMemory() = default;
};
```

Each storage scheme is just a wrapper over a large array of raw bytes that defines how an image is stored in it. They all have their own LRU buffer and page table and must define the different ways to address image pixels.

---

The original lab assignment can be found 
- [here](https://cse.iitkgp.ac.in/~abhij/course/theory/OS/Spring26/LA9.pdf)
