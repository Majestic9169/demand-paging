#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <vector>
using namespace std;

constexpr int PAGE_SIZE{4096};

uint64_t d2(int row, int col, int i, int j) {
  return (row - i) * (row - i) + (col - j) * (col - j);
}

typedef struct frame_t {
  int page_id;
  struct frame_t *next;
  struct frame_t *prev;
  array<uint8_t, PAGE_SIZE> data;
} frame_t;

class PageTable {
private:
  vector<frame_t *> table;

public:
  uint64_t page_faults{0};

  PageTable(int max_pages) : table(max_pages, nullptr) {}

  /* return frame on success or null on failure */
  frame_t *find(int page_id) {
    if (table[page_id] != nullptr) {
      return table[page_id];
    } else {
      page_faults++;
      return nullptr;
    }
  }

  /* insert page entry in table when loaded from physical memory */
  void insert(int page_id, frame_t *f) { table[page_id] = f; }

  /* remove entry from table when least recently used frame is evicted from
   * buffer */
  void remove(frame_t *f) { table[f->page_id] = nullptr; }
};

class LRUBuffer {
private:
  frame_t *head{nullptr};
  frame_t *tail{nullptr};
  uint64_t frames_used{0};
  const uint64_t frames_available;

  void promote(frame_t *frame) {
    frame->prev->next = frame->next;
    if (frame != tail) {
      frame->next->prev = frame->prev;
    } else {
      tail = frame->prev;
    }
    frame->next = head;
    head->prev = frame;
    frame->prev = nullptr;
    head = frame;
  }

  uint8_t read(frame_t *f, size_t d) const { return f->data[d]; }

  frame_t *push(int page_id, array<uint8_t, PAGE_SIZE> data) {
    frame_t *tmp{new frame_t};

    tmp->data = std::move(data);
    tmp->next = head;
    tmp->prev = nullptr;
    tmp->page_id = page_id;

    if (head != nullptr) {
      head->prev = tmp;
    } else {
      tail = tmp;
    }

    head = tmp;

    frames_used++;

    return head;
  }

  frame_t *pop() {
    frame_t *tmp{tail};

    if (tail->prev) {
      tail->prev->next = nullptr;
    } else {
      head = nullptr;
    }
    tail = tail->prev;

    frames_used--;
    return tmp;
  }

public:
  uint64_t mem_access{0};

  LRUBuffer(const int f) : frames_available(f) {}

  uint8_t fetch(frame_t *frame, size_t offset) {
    mem_access++;

    if (frame != head) {
      promote(frame);
    }

    return read(frame, offset);
  }

  frame_t *write(uint8_t val, frame_t *frame, size_t offset) {
    mem_access++;

    if (frame != head) {
      promote(frame);
    }

    frame->data[offset] = val;
    return frame;
  }

  frame_t *insert(int page_id, array<uint8_t, PAGE_SIZE> data, PageTable *pt) {
    if (frames_used >= frames_available) {
      frame_t *tmp = pop();
      pt->remove(tmp);
      delete tmp;
    }
    return push(page_id, data);
  }

  void print() const {
    frame_t *curr{head};
    cout << hex;
    while (curr != nullptr) {
      for (const auto &e : curr->data) {
        printf("%3d ", e);
      }
      cout << "-> ";
      curr = curr->next;
    }
    cout << dec << endl;
  }
};

class PhysicalMemory {
private:
  // interfacing tlb with phys mem
  array<uint8_t, PAGE_SIZE> load_page(int page_id) {
    array<uint8_t, PAGE_SIZE> frame;
    memcpy(frame.data(), data.data() + page_id * PAGE_SIZE,
           min((size_t)PAGE_SIZE, total_size - (page_id * PAGE_SIZE)));
    return frame;
  }
  void write_page(frame_t *frame) {
    size_t off = frame->page_id * PAGE_SIZE;
    size_t len = min((size_t)PAGE_SIZE, total_size - off);

    memcpy(data.data() + off, frame->data.data(), len);
  }

protected:
  // internal structures
  LRUBuffer lru;
  PageTable pagetable;
  // ppm header data
  int width;
  int height;
  int maxval;
  // actual file data and helpful pointer
  vector<uint8_t> data;
  size_t in_image_base;
  size_t out_image_base;
  size_t total_size;
  virtual void load_image(const vector<uint8_t> &raw) = 0;

public:
  int get_width() const { return width; }
  int get_height() const { return height; }
  // file interfacing methods
  virtual void save_image(filesystem::path path) const = 0;
  virtual ~PhysicalMemory() = default;

  // mem accesses
  virtual array<uint64_t, 3> read_addr(int i, int j) = 0;
  virtual array<uint64_t, 3> write_addr(int i, int j) = 0;
  uint8_t fetch_byte(size_t addr) {
    int page_id = addr >> 12;
    int offset = addr & 0x0FFF;

    frame_t *f = pagetable.find(page_id);
    if (f != nullptr) {
      return lru.fetch(f, offset);
    } else {
      f = lru.insert(page_id, load_page(page_id), &pagetable);
      pagetable.insert(page_id, f);
      return lru.fetch(f, offset);
    }
  }
  uint64_t fetch_pointer(size_t addr) {
    int page_id = addr >> 12;
    int offset = addr & 0x0FFF;

    frame_t *f = pagetable.find(page_id);
    if (f == nullptr) {
      f = lru.insert(page_id, load_page(page_id), &pagetable);
      pagetable.insert(page_id, f);
    }

    lru.fetch(f, offset);

    uint64_t ptr = 0;
    for (int b = 0; b < 8; b++) {
      ptr |= static_cast<uint64_t>(f->data[offset + b]) << (b * 8);
    }

    return ptr;
  }
  void write_byte(uint8_t val, size_t addr) {
    int page_id = addr >> 12;
    int offset = addr & 0x0FFF;

    frame_t *f = pagetable.find(page_id);
    if (f != nullptr) {
      lru.write(val, f, offset);
    } else {
      f = lru.insert(page_id, load_page(page_id), &pagetable);
      pagetable.insert(page_id, f);
      lru.write(val, f, offset);
    }

    // direct write due to how slow memcpy is
    data[addr] = val;
  }
  void print_stats(const string &str) const {
    double total_time =
        lru.mem_access * 100 * 1e-9 + pagetable.page_faults * 10 * 1e-3;
    cout << endl;
    cout << "+++ " << str << endl;
    cout << "    " << "Total number of memory accesses: " << lru.mem_access
         << endl;
    cout << "    "
         << "Total number of page faults:     " << pagetable.page_faults
         << endl;
    cout << "    " << "Page fault rate (percentage):    "
         << (pagetable.page_faults / static_cast<double>(lru.mem_access)) * 100
         << endl;
    cout << "    " << "Total memory access time:        " << total_time << endl;
  }
  void parse_header(ifstream &f) {
    string file_type;
    f >> file_type;
    f >> width >> height;
    f >> maxval;
    f.ignore(1); // skip newline
    // printf("+++ filetype: %s | %dx%d (%d)\n", file_type.c_str(), width,
    // height, maxval);
  }

  void fetch_pixel(array<uint64_t, 3> &avg, int row, int col) {
    array<size_t, 3> pix = read_addr(row, col);
    avg[0] += fetch_byte(pix[0]);
    avg[1] += fetch_byte(pix[1]);
    avg[2] += fetch_byte(pix[2]);
  }

  void write_pixel(array<uint64_t, 3> &avg, int i, int j) {
    array<size_t, 3> write{write_addr(i, j)};
    write_byte(avg[0], write[0]);
    write_byte(avg[1], write[1]);
    write_byte(avg[2], write[2]);
  }

  PhysicalMemory(int f, int w, int h, int m)
      : lru(f), pagetable(w * h * 6 + h * 8 * 6), width(w), height(h),
        maxval(m) {};
};

class Scheme1 : public PhysicalMemory {
private:
  size_t channel_size;
  uint64_t R_base, G_base, B_base;
  uint64_t r_base, g_base, b_base;

public:
  Scheme1(int f, int w, int h, int m, const vector<uint8_t> &raw)
      : PhysicalMemory(f, w, h, m) {
    load_image(raw);
  }

  void load_image(const vector<uint8_t> &raw) override {

    channel_size = width * height;

    in_image_base = 0;
    out_image_base = 3 * channel_size;
    total_size = 6 * channel_size;

    R_base = in_image_base + 0 * channel_size;
    G_base = in_image_base + 1 * channel_size;
    B_base = in_image_base + 2 * channel_size;
    r_base = in_image_base + 3 * channel_size;
    g_base = in_image_base + 4 * channel_size;
    b_base = in_image_base + 5 * channel_size;

    data.resize(total_size);

    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        data[R_base + pix] = raw[pix * 3 + 0];
        data[G_base + pix] = raw[pix * 3 + 1];
        data[B_base + pix] = raw[pix * 3 + 2];
      }
    }
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    size_t idx = i * width + j;
    return {R_base + idx, G_base + idx, B_base + idx};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    size_t idx = i * width + j;
    return {r_base + idx, g_base + idx, b_base + idx};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    f << "P6\n" << width << " " << height << "\n" << maxval << "\n";
    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        f.put(data[r_base + pix]);
        f.put(data[g_base + pix]);
        f.put(data[b_base + pix]);
      }
    }
  }
};

class Scheme2 : public PhysicalMemory {
private:
  size_t channel_size;

public:
  Scheme2(int f, int w, int h, int m, const vector<uint8_t> &raw)
      : PhysicalMemory(f, w, h, m) {
    load_image(raw);
  }

  void load_image(const vector<uint8_t> &raw) override {

    channel_size = width * height;

    in_image_base = 0;
    out_image_base = 3 * channel_size;
    total_size = 6 * channel_size;

    data.resize(6 * width * height);

    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        data[in_image_base + 3 * pix + 0] = raw[pix * 3 + 0];
        data[in_image_base + 3 * pix + 1] = raw[pix * 3 + 1];
        data[in_image_base + 3 * pix + 2] = raw[pix * 3 + 2];
      }
    }
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    size_t idx = i * width + j;
    return {in_image_base + 3 * idx, in_image_base + 3 * idx + 1,
            in_image_base + 3 * idx + 2};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    size_t idx = i * width + j;
    return {out_image_base + 3 * idx, out_image_base + 3 * idx + 1,
            out_image_base + 3 * idx + 2};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    f << "P6\n" << width << " " << height << "\n" << maxval << "\n";
    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        f.put(data[out_image_base + 3 * pix + 0]);
        f.put(data[out_image_base + 3 * pix + 1]);
        f.put(data[out_image_base + 3 * pix + 2]);
      }
    }
  }
};

class Scheme3 : public PhysicalMemory {
private:
  size_t channel_size;

public:
  Scheme3(int f, int w, int h, int m, const vector<uint8_t> &raw)
      : PhysicalMemory(f, w, h, m) {
    load_image(raw);
  }

  void load_image(const vector<uint8_t> &raw) override {

    channel_size = width * height;

    in_image_base = 0;
    out_image_base = 4 * channel_size;
    total_size = 8 * channel_size;

    data.resize(total_size);

    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        data[in_image_base + 4 * pix + 0] = raw[pix * 3 + 0];
        data[in_image_base + 4 * pix + 1] = raw[pix * 3 + 1];
        data[in_image_base + 4 * pix + 2] = raw[pix * 3 + 2];
        data[in_image_base + 4 * pix + 3] = 0; // padding byte
      }
    }
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    size_t idx = i * width + j;
    return {in_image_base + 4 * idx, in_image_base + 4 * idx + 1,
            in_image_base + 4 * idx + 2};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    size_t idx = i * width + j;
    return {out_image_base + 4 * idx, out_image_base + 4 * idx + 1,
            out_image_base + 4 * idx + 2};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    f << "P6\n" << width << " " << height << "\n" << maxval << "\n";
    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        f.put(data[out_image_base + 4 * pix + 0]);
        f.put(data[out_image_base + 4 * pix + 1]);
        f.put(data[out_image_base + 4 * pix + 2]);
      }
    }
  }

  void print_stats(const string &str) const {
    double total_time =
        (lru.mem_access / 3.0) * 100 * 1e-9 + pagetable.page_faults * 10 * 1e-3;
    cout << endl;
    cout << "+++ " << str << endl;
    cout << "    " << "Total number of memory accesses: "
         << static_cast<uint64_t>(lru.mem_access / 3)
         << endl; // divide by 3 because 1 pix = 1 acc
    cout << "    "
         << "Total number of page faults:     " << pagetable.page_faults
         << endl;
    cout << "    " << "Page fault rate (percentage):    "
         << (pagetable.page_faults / static_cast<double>(lru.mem_access)) * 100
         << endl;
    cout << "    " << "Total memory access time:        " << total_time << endl;
  }
};

class Scheme4 : public PhysicalMemory {
private:
  size_t channel_size;
  size_t index_size;
  size_t RP_base, GP_base, BP_base;
  size_t rp_base, gp_base, bp_base;
  size_t R_base, G_base, B_base;
  size_t r_base, g_base, b_base;

public:
  Scheme4(int f, int w, int h, int m, const vector<uint8_t> &raw)
      : PhysicalMemory(f, w, h, m) {
    load_image(raw);
  }

  void load_image(const vector<uint8_t> &raw) override {

    channel_size = width * height;
    index_size = height * 8; // size of pointer = 8

    in_image_base = 0;

    RP_base = 0;
    R_base = RP_base + index_size;
    GP_base = R_base + channel_size;
    G_base = GP_base + index_size;
    BP_base = G_base + channel_size;
    B_base = BP_base + index_size;

    out_image_base = B_base + channel_size;

    rp_base = out_image_base;
    r_base = rp_base + index_size;
    gp_base = r_base + channel_size;
    g_base = gp_base + index_size;
    bp_base = g_base + channel_size;
    b_base = bp_base + index_size;

    total_size = b_base + channel_size;

    data.resize(total_size);

    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        data[R_base + pix] = raw[pix * 3 + 0];
        data[G_base + pix] = raw[pix * 3 + 1];
        data[B_base + pix] = raw[pix * 3 + 2];
      }
      uint64_t R_row_addr = R_base + i * width;
      uint64_t G_row_addr = G_base + i * width;
      uint64_t B_row_addr = B_base + i * width;
      uint64_t r_row_addr = r_base + i * width;
      uint64_t g_row_addr = g_base + i * width;
      uint64_t b_row_addr = b_base + i * width;

      memcpy(&data[RP_base + i * 8], &R_row_addr, 8);
      memcpy(&data[GP_base + i * 8], &G_row_addr, 8);
      memcpy(&data[BP_base + i * 8], &B_row_addr, 8);
      memcpy(&data[rp_base + i * 8], &r_row_addr, 8);
      memcpy(&data[gp_base + i * 8], &g_row_addr, 8);
      memcpy(&data[bp_base + i * 8], &b_row_addr, 8);
    }
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    uint64_t R_row{fetch_pointer(RP_base + i * 8)};
    uint64_t G_row{fetch_pointer(GP_base + i * 8)};
    uint64_t B_row{fetch_pointer(BP_base + i * 8)};
    // printf("fetched (%d, %d) from %lu, %lu, %lu\n", i, j, R_row, G_row,
    // B_row);
    return {R_row + j, G_row + j, B_row + j};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    uint64_t r_row{fetch_pointer(rp_base + i * 8)};
    uint64_t g_row{fetch_pointer(gp_base + i * 8)};
    uint64_t b_row{fetch_pointer(bp_base + i * 8)};
    return {r_row + j, g_row + j, b_row + j};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    f << "P6\n" << width << " " << height << "\n" << maxval << "\n";
    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        f.put(data[r_base + pix]);
        f.put(data[g_base + pix]);
        f.put(data[b_base + pix]);
      }
    }
  }
};

class Scheme5 : public PhysicalMemory {
private:
  size_t channel_size;
  size_t index_size;
  size_t RGBP_base;
  size_t RGB_base;
  size_t rgbp_base;
  size_t rgb_base;

public:
  Scheme5(int f, int w, int h, int m, const vector<uint8_t> &raw)
      : PhysicalMemory(f, w, h, m) {
    load_image(raw);
  }

  void load_image(const vector<uint8_t> &raw) override {

    channel_size = width * height * 3;
    index_size = height * 8; // size of pointer = 8

    in_image_base = 0;
    RGBP_base = 0;
    RGB_base = RGBP_base + index_size;
    out_image_base = RGB_base + channel_size;
    rgbp_base = out_image_base;
    rgb_base = rgbp_base + index_size;
    total_size = rgb_base + channel_size;

    data.resize(total_size);

    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        data[RGB_base + 3 * pix + 0] = raw[pix * 3 + 0];
        data[RGB_base + 3 * pix + 1] = raw[pix * 3 + 1];
        data[RGB_base + 3 * pix + 2] = raw[pix * 3 + 2];
      }

      uint64_t RGB_row_addr = RGB_base + i * width * 3;
      uint64_t rgb_row_addr = rgb_base + i * width * 3;

      memcpy(&data[RGBP_base + i * 8], &RGB_row_addr, 8);
      memcpy(&data[rgbp_base + i * 8], &rgb_row_addr, 8);
    }
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    // one pointer fetch per byte???
    // very expensive and not required but it matches the required value
    uint64_t RGB_row_1{fetch_pointer(RGBP_base + i * 8)};
    uint64_t RGB_row_2{fetch_pointer(RGBP_base + i * 8)};
    uint64_t RGB_row_3{fetch_pointer(RGBP_base + i * 8)};
    return {RGB_row_1 + 3 * j + 0, RGB_row_2 + 3 * j + 1,
            RGB_row_3 + 3 * j + 2};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    uint64_t rgb_row_1{fetch_pointer(rgbp_base + i * 8)};
    uint64_t rgb_row_2{fetch_pointer(rgbp_base + i * 8)};
    uint64_t rgb_row_3{fetch_pointer(rgbp_base + i * 8)};
    return {rgb_row_1 + 3 * j + 0, rgb_row_2 + 3 * j + 1,
            rgb_row_3 + 3 * j + 2};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    f << "P6\n" << width << " " << height << "\n" << maxval << "\n";
    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        f.put(data[rgb_base + 3 * pix + 0]);
        f.put(data[rgb_base + 3 * pix + 1]);
        f.put(data[rgb_base + 3 * pix + 2]);
      }
    }
  }
};

class Scheme6 : public PhysicalMemory {
private:
  size_t channel_size;
  size_t index_size;
  size_t RGBP_base;
  size_t RGB_base;
  size_t rgbp_base;
  size_t rgb_base;

public:
  Scheme6(int f, int w, int h, int m, const vector<uint8_t> &raw)
      : PhysicalMemory(f, w, h, m) {
    load_image(raw);
  }

  void load_image(const vector<uint8_t> &raw) override {
    index_size = height * 8;
    channel_size = width * height * 4;

    RGBP_base = 0;
    RGB_base = RGBP_base + index_size;
    out_image_base = RGB_base + channel_size;
    rgbp_base = out_image_base;
    rgb_base = rgbp_base + index_size;
    total_size = rgb_base + channel_size;

    data.resize(total_size, 0);

    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        size_t base = RGB_base + pix * 4;
        data[base + 0] = raw[pix * 3 + 0];
        data[base + 1] = raw[pix * 3 + 1];
        data[base + 2] = raw[pix * 3 + 2];
        data[base + 3] = 0;
      }
      uint64_t RGB_row_addr = RGB_base + i * width * 4;
      uint64_t rgb_row_addr = rgb_base + i * width * 4;
      memcpy(&data[RGBP_base + i * 8], &RGB_row_addr, 8);
      memcpy(&data[rgbp_base + i * 8], &rgb_row_addr, 8);
    }
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    uint64_t row = fetch_pointer(RGBP_base + i * 8);
    uint64_t row1 = fetch_pointer(RGBP_base + i * 8);
    uint64_t row2 = fetch_pointer(RGBP_base + i * 8);
    size_t struct_base = j * 4;
    return {row + struct_base + 0, row1 + struct_base + 1,
            row2 + struct_base + 2};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    uint64_t row = fetch_pointer(rgbp_base + i * 8);
    uint64_t row1 = fetch_pointer(rgbp_base + i * 8);
    uint64_t row2 = fetch_pointer(rgbp_base + i * 8);
    size_t struct_base = j * 4;
    return {row + struct_base + 0, row1 + struct_base + 1,
            row2 + struct_base + 2};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    f << "P6\n" << width << " " << height << "\n" << maxval << "\n";
    for (int i = 0; i < height; i++) {
      for (int j = 0; j < width; j++) {
        size_t pix = i * width + j;
        size_t base = rgb_base + pix * 4;
        f.put(data[base + 0]);
        f.put(data[base + 1]);
        f.put(data[base + 2]);
      }
    }
  }

  void print_stats(const string &str) const {
    double total_time =
        (lru.mem_access / 3.0) * 100 * 1e-9 + pagetable.page_faults * 10 * 1e-3;
    cout << endl;
    cout << "+++ " << str << endl;
    cout << "    " << "Total number of memory accesses: "
         << static_cast<uint64_t>(lru.mem_access / 3)
         << endl; // divide by 3 because 1 pix = 1 acc
    cout << "    "
         << "Total number of page faults:     " << pagetable.page_faults
         << endl;
    cout << "    " << "Page fault rate (percentage):    "
         << (pagetable.page_faults / static_cast<double>(lru.mem_access)) * 100
         << endl;
    cout << "    " << "Total memory access time:        " << total_time << endl;
  }
};

void calc_avg(array<uint64_t, 3> &avg, int counter) {
  avg[0] /= counter;
  avg[1] /= counter;
  avg[2] /= counter;
  avg[0] &= 0x0FF;
  avg[1] &= 0x0FF;
  avg[2] &= 0x0FF;
}

int main(int argc, char **argv) {
  /* parse args */
  if (argc != 4) {
    fprintf(stderr, "usage: %s <blur_radius> <no_frames> <input_ppm_file>\n",
            argv[0]);
    exit(1);
  }

  const int radius{atoi(argv[1])};
  const int no_frames{atoi(argv[2])};
  const string filepath{argv[3]};

  cout << "+++ k = " << radius << " f = " << no_frames << endl;

  string file_type;
  int w, h, m;
  ifstream f{filepath, ios::binary};
  f >> file_type;
  f >> w >> h;
  f >> m;
  f.ignore(1); // skip newline
  printf("+++ %s filetype: %s | %dx%d (%d)\n", filepath.c_str(),
         file_type.c_str(), w, h, m);

  const vector<uint8_t> raw{istreambuf_iterator<char>(f), {}};

  Scheme1 s_1(no_frames, w, h, m, raw);
  Scheme2 s_2(no_frames, w, h, m, raw);
  Scheme3 s_3(no_frames, w, h, m, raw);
  Scheme4 s_4(no_frames, w, h, m, raw);
  Scheme5 s_5(no_frames, w, h, m, raw);
  Scheme6 s_6(no_frames, w, h, m, raw);

  for (int i = 0; i < h; i++) {
    for (int j = 0; j < w; j++) {
      int rowstart = max(i - radius, 0);
      int rowend = min(i + radius, h - 1);
      int colstart = max(j - radius, 0);
      int colend = min(j + radius, w - 1);

      array<uint64_t, 3> s1_avg{0, 0, 0};
      array<uint64_t, 3> s2_avg{0, 0, 0};
      array<uint64_t, 3> s3_avg{0, 0, 0};
      array<uint64_t, 3> s4_avg{0, 0, 0};
      array<uint64_t, 3> s5_avg{0, 0, 0};
      array<uint64_t, 3> s6_avg{0, 0, 0};
      int counter = 0;

      for (int row = rowstart; row <= rowend; row++) {
        for (int col = colstart; col <= colend; col++) {
          if (d2(row, col, i, j) <= radius * radius) {
            s_1.fetch_pixel(s1_avg, row, col);
            s_2.fetch_pixel(s2_avg, row, col);
            s_3.fetch_pixel(s3_avg, row, col);
            s_4.fetch_pixel(s4_avg, row, col);
            s_5.fetch_pixel(s5_avg, row, col);
            s_6.fetch_pixel(s6_avg, row, col);
            counter++;
          }
        }
      }

      calc_avg(s1_avg, counter);
      calc_avg(s2_avg, counter);
      calc_avg(s3_avg, counter);
      calc_avg(s4_avg, counter);
      calc_avg(s5_avg, counter);
      calc_avg(s6_avg, counter);

      s_1.write_pixel(s1_avg, i, j);
      s_2.write_pixel(s2_avg, i, j);
      s_3.write_pixel(s3_avg, i, j);
      s_4.write_pixel(s4_avg, i, j);
      s_5.write_pixel(s5_avg, i, j);
      s_6.write_pixel(s6_avg, i, j);
    }
  }

  s_1.save_image("scheme1.ppm");
  s_1.print_stats("Scheme 1: Three static arrays");

  s_2.save_image("scheme2.ppm");
  s_2.print_stats("Scheme 2: One static array of char");

  s_3.save_image("scheme3.ppm");
  s_3.print_stats("Scheme 3: One static array of struct");

  s_4.save_image("scheme4.ppm");
  s_4.print_stats("Scheme 4: Three dynamic arrays");

  s_5.save_image("scheme5.ppm");
  s_5.print_stats("Scheme 5: One dynamic array of char");

  s_6.save_image("scheme6.ppm");
  s_6.print_stats("Scheme 6: One dynamic array of struct");
}
