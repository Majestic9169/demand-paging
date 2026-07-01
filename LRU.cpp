#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <getopt.h>
#include <ios>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
using namespace std;

#define BBLU "\033[1;34m"
#define REDHB "\033[0;101m"
#define BRED "\033[1;31m"
#define COLOR_RESET "\033[0m"

#define LOG_TIME()                                                             \
  {                                                                            \
    time_t now = time(NULL);                                                   \
    char buf[20];                                                              \
    strftime(buf, sizeof(buf), "%H:%M:%S", localtime(&now));                   \
    printf("[" BBLU "%s" COLOR_RESET "] ", buf);                               \
  }

#define INFO(fmt, ...)                                                         \
  do {                                                                         \
    LOG_TIME();                                                                \
    printf(fmt "\n", ##__VA_ARGS__);                                           \
    fflush(stdout);                                                            \
  } while (0)

#define ERROR(fmt, ...)                                                        \
  do {                                                                         \
    LOG_TIME();                                                                \
    printf(BRED "[ERROR]" COLOR_RESET " " fmt "    (%s:%d)\n", ##__VA_ARGS__,  \
           __FILE__, __LINE__);                                                \
    fflush(stdout);                                                            \
  } while (0)

constexpr int PAGE_SIZE{4096};
constexpr int POINTER_SIZE{8};
static int MAX_PAGES{0};

enum scheme_t {
  SCHEME_1 = 1,
  SCHEME_2,
  SCHEME_3,
  SCHEME_4,
  SCHEME_5,
  SCHEME_6,
};

class Image {
public:
  explicit Image(std::filesystem::path file_name) : m_file_name(file_name) {
    std::ifstream f{m_file_name, std::ios::binary};
    parse_header(f);
    print_metadata();
    m_raw_data.assign(std::istreambuf_iterator<char>(f), {});
    INFO("image file converted to raw vector");
  }

  void print_metadata() const noexcept {
    INFO("%s filetype: %s | %dx%d (%d)", m_file_name.c_str(),
         m_file_type.c_str(), m_width, m_height, m_max_value);
  }

  void parse_header(std::ifstream &f) {
    f >> m_file_type;
    f >> m_width >> m_height;
    f >> m_max_value;
    f.ignore(1); // skip newline
  }

  void save_header(std::ofstream &of) const {
    of << m_file_type << "\n"
       << m_width << " " << m_height << "\n"
       << m_max_value << "\n";
  }

  [[nodiscard]] int w() const noexcept { return m_width; }
  [[nodiscard]] int h() const noexcept { return m_height; }
  [[nodiscard]] const std::vector<uint8_t> &data() const noexcept {
    return m_raw_data;
  }

private:
  std::filesystem::path m_file_name;
  std::string m_file_type{"P6"};
  int m_width{0};
  int m_height{0};
  int m_max_value{255};
  std::vector<uint8_t> m_raw_data{};
};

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
public:
  PageTable(int max_pages) : m_table(max_pages, nullptr) {}

  /* return frame on success or null on failure */
  frame_t *find(int page_id) {
    if (m_table[page_id] != nullptr) {
      return m_table[page_id];
    } else {
      m_page_faults++;
      return nullptr;
    }
  }

  /* insert page entry in table when loaded from physical memory */
  void insert(int page_id, frame_t *f) { m_table[page_id] = f; }

  /* remove entry from table when least recently used frame is evicted from
   * buffer */
  void remove(frame_t *f) { m_table[f->page_id] = nullptr; }

  [[nodiscard]] const uint64_t &page_faults() const noexcept {
    return m_page_faults;
  }

private:
  vector<frame_t *> m_table;
  uint64_t m_page_faults{0};
};

class LRUBuffer {
public:
  LRUBuffer(const int f) : frames_available(f) {}

  ~LRUBuffer() {
    frame_t *curr{head};
    while (curr != nullptr) {
      frame_t *next = curr->next;
      delete curr;
      curr = next;
    }
    head = nullptr;
    tail = nullptr;
  }

  uint8_t fetch(frame_t *frame, size_t offset) {
    m_mem_access++;
    if (frame != head) {
      promote(frame);
    }
    return read(frame, offset);
  }

  frame_t *write(uint8_t val, frame_t *frame, size_t offset) {
    m_mem_access++;

    if (frame != head) {
      promote(frame);
    }

    frame->data[offset] = val;
    return frame;
  }

  [[nodiscard]] frame_t *insert(int page_id, array<uint8_t, PAGE_SIZE> data,
                                std::shared_ptr<PageTable> pt) {
    if (frames_used >= frames_available) {
      frame_t *tmp = pop();
      pt->remove(tmp);
      delete tmp;
    }
    return push(page_id, data);
  }

  void print() const noexcept {
    frame_t *curr{head};
    INFO("printing LRU Buffer");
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

  [[nodiscard]] const uint64_t &mem_access() const noexcept {
    return m_mem_access;
  }

private:
  uint64_t m_mem_access{0};
  frame_t *head{nullptr};
  frame_t *tail{nullptr};
  uint64_t frames_used{0};
  const uint64_t frames_available;

  LRUBuffer(const LRUBuffer &) = delete;
  LRUBuffer(LRUBuffer &&) = delete;
  LRUBuffer &operator=(LRUBuffer) = delete;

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

  [[nodiscard]] const uint8_t &read(frame_t *f, size_t d) const {
    return f->data[d];
  }

  [[nodiscard]] frame_t *push(int page_id, array<uint8_t, PAGE_SIZE> data) {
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

  [[nodiscard]] frame_t *pop() {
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
};

class PhysicalMemory {
public:
  PhysicalMemory(int f, const Image &image)
      : lru(f), m_image(image), pagetable(make_shared<PageTable>(MAX_PAGES)),
        data(load_image(m_image.data())) {}

  virtual ~PhysicalMemory() = default;

  [[nodiscard]] inline size_t idx(int i, int j) const noexcept {
    return static_cast<size_t>(i) * m_image.w() + j;
  }

  uint8_t fetch_byte(int addr) {
    int page_id = addr >> 12;
    int offset = addr & 0x0FFF;

    frame_t *f = pagetable->find(page_id);
    if (f != nullptr) {
      return lru.fetch(f, offset);
    } else {
      f = lru.insert(page_id, load_page(page_id), pagetable);
      pagetable->insert(page_id, f);
      return lru.fetch(f, offset);
    }
  }

  uint64_t fetch_pointer(int addr) {
    int page_id = addr >> 12;
    int offset = addr & 0x0FFF;

    frame_t *f = pagetable->find(page_id);
    if (f == nullptr) {
      f = lru.insert(page_id, load_page(page_id), pagetable);
      pagetable->insert(page_id, f);
    }

    lru.fetch(f, offset);
    uint64_t ptr = 0;
    for (int b = 0; b < 8; b++) {
      ptr |= static_cast<uint64_t>(f->data[offset + b]) << (b * 8);
    }

    return ptr;
  }

  void write_byte(uint8_t val, int addr) {
    int page_id = addr >> 12;
    int offset = addr & 0x0FFF;

    frame_t *f = pagetable->find(page_id);
    if (f != nullptr) {
      lru.write(val, f, offset);
    } else {
      f = lru.insert(page_id, load_page(page_id), pagetable);
      pagetable->insert(page_id, f);
      lru.write(val, f, offset);
    }

    // direct write due to how slow memcpy is
    data[addr] = val;
  }

  void print_stats(std::string_view str) const noexcept {
    // clang-format off
    const double accesses{lru.mem_access() / access_divisor()};
    const double total_time{ accesses * 100.0 * 1e9 + static_cast<double>(pagetable->page_faults() * 10 * 1e-3)};
    INFO("+++ %s", str.data());
    INFO("Total number of memory accesses: %0.0f", accesses);
    INFO("Total number of page faults:     %lu", pagetable->page_faults());
    INFO("Page fault rate (percentage):    %0.6f", (pagetable->page_faults() / accesses) * 100);
    INFO("Total memory access time:        %0.9f", total_time);
    // clang-format on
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

  // file interfacing methods
  virtual void save_image(filesystem::path path) const = 0;

  // mem accesses
  virtual array<uint64_t, 3> read_addr(int i, int j) = 0;
  virtual array<uint64_t, 3> write_addr(int i, int j) = 0;

protected:
  // ppm header data
  const Image &m_image;
  // internal structures
  LRUBuffer lru;
  std::shared_ptr<PageTable> pagetable;
  // actual file data and helpful pointers
  vector<uint8_t> data;
  size_t in_image_base;
  size_t out_image_base;
  size_t total_size;
  [[nodiscard]] virtual std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) {
    return std::vector<uint8_t>(MAX_PAGES, 0); // tmp stub, should never be used
  }
  [[nodiscard]] virtual double access_divisor() const noexcept { return 1.0; }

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
};

class Scheme1 : public PhysicalMemory {
private:
  uint64_t R_base, G_base, B_base;
  uint64_t r_base, g_base, b_base;

public:
  Scheme1(int f, const Image &image) : PhysicalMemory(f, image) {}

  [[nodiscard]] std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) override {
    const auto channel_size{m_image.w() * m_image.h()};

    in_image_base = 0;
    out_image_base = 3 * channel_size;
    total_size = 6 * channel_size;

    R_base = in_image_base + 0 * channel_size;
    G_base = in_image_base + 1 * channel_size;
    B_base = in_image_base + 2 * channel_size;
    r_base = in_image_base + 3 * channel_size;
    g_base = in_image_base + 4 * channel_size;
    b_base = in_image_base + 5 * channel_size;

    std::vector<uint8_t> tmp_data(total_size);

    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        tmp_data[R_base + pix] = raw[pix * 3 + 0];
        tmp_data[G_base + pix] = raw[pix * 3 + 1];
        tmp_data[B_base + pix] = raw[pix * 3 + 2];
      }
    }

    return tmp_data;
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    size_t idx = i * m_image.w() + j;
    return {R_base + idx, G_base + idx, B_base + idx};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    size_t idx = i * m_image.w() + j;
    return {r_base + idx, g_base + idx, b_base + idx};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    m_image.save_header(f);
    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        f.put(data[r_base + pix]);
        f.put(data[g_base + pix]);
        f.put(data[b_base + pix]);
      }
    }
  }
};

class Scheme2 : public PhysicalMemory {
public:
  Scheme2(int f, const Image &image) : PhysicalMemory(f, image) {}

  [[nodiscard]] std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) override {

    const auto channel_size = m_image.w() * m_image.h();

    in_image_base = 0;
    out_image_base = 3 * channel_size;
    total_size = 6 * channel_size;

    std::vector<uint8_t> tmp_data(total_size);

    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        tmp_data[in_image_base + 3 * pix + 0] = raw[pix * 3 + 0];
        tmp_data[in_image_base + 3 * pix + 1] = raw[pix * 3 + 1];
        tmp_data[in_image_base + 3 * pix + 2] = raw[pix * 3 + 2];
      }
    }

    return tmp_data;
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    size_t idx = i * m_image.w() + j;
    return {in_image_base + 3 * idx, in_image_base + 3 * idx + 1,
            in_image_base + 3 * idx + 2};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    size_t idx = i * m_image.w() + j;
    return {out_image_base + 3 * idx, out_image_base + 3 * idx + 1,
            out_image_base + 3 * idx + 2};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    m_image.save_header(f);
    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        f.put(data[out_image_base + 3 * pix + 0]);
        f.put(data[out_image_base + 3 * pix + 1]);
        f.put(data[out_image_base + 3 * pix + 2]);
      }
    }
  }
};

class Scheme3 : public PhysicalMemory {
public:
  Scheme3(int f, const Image &image) : PhysicalMemory(f, image) {}

  [[nodiscard]] std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) override {
    const auto channel_size = m_image.w() * m_image.h();

    in_image_base = 0;
    out_image_base = 4 * channel_size;
    total_size = 8 * channel_size;

    std::vector<uint8_t> tmp_data(total_size);

    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        tmp_data[in_image_base + 4 * pix + 0] = raw[pix * 3 + 0];
        tmp_data[in_image_base + 4 * pix + 1] = raw[pix * 3 + 1];
        tmp_data[in_image_base + 4 * pix + 2] = raw[pix * 3 + 2];
        tmp_data[in_image_base + 4 * pix + 3] = 0; // padding byte
      }
    }

    return tmp_data;
  }

  array<uint64_t, 3> read_addr(int i, int j) override {
    size_t idx = i * m_image.w() + j;
    return {in_image_base + 4 * idx, in_image_base + 4 * idx + 1,
            in_image_base + 4 * idx + 2};
  }

  array<uint64_t, 3> write_addr(int i, int j) override {
    size_t idx = i * m_image.w() + j;
    return {out_image_base + 4 * idx, out_image_base + 4 * idx + 1,
            out_image_base + 4 * idx + 2};
  }

  void save_image(filesystem::path path) const override {
    ofstream f(path, ios::binary);
    m_image.save_header(f);
    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        f.put(data[out_image_base + 4 * pix + 0]);
        f.put(data[out_image_base + 4 * pix + 1]);
        f.put(data[out_image_base + 4 * pix + 2]);
      }
    }
  }

  [[nodiscard]] double access_divisor() const noexcept override { return 3.0; }
};

class Scheme4 : public PhysicalMemory {
private:
  size_t RP_base, GP_base, BP_base;
  size_t rp_base, gp_base, bp_base;
  size_t R_base, G_base, B_base;
  size_t r_base, g_base, b_base;

public:
  Scheme4(int f, const Image &image) : PhysicalMemory(f, image) {}

  [[nodiscard]] std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) override {
    const auto channel_size = m_image.w() * m_image.h();
    const auto index_size = m_image.h() * POINTER_SIZE;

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

    std::vector<uint8_t> tmp_data(total_size);

    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        tmp_data[R_base + pix] = raw[pix * 3 + 0];
        tmp_data[G_base + pix] = raw[pix * 3 + 1];
        tmp_data[B_base + pix] = raw[pix * 3 + 2];
      }
      uint64_t R_row_addr = R_base + i * m_image.w();
      uint64_t G_row_addr = G_base + i * m_image.w();
      uint64_t B_row_addr = B_base + i * m_image.w();
      uint64_t r_row_addr = r_base + i * m_image.w();
      uint64_t g_row_addr = g_base + i * m_image.w();
      uint64_t b_row_addr = b_base + i * m_image.w();

      memcpy(&tmp_data[RP_base + i * 8], &R_row_addr, 8);
      memcpy(&tmp_data[GP_base + i * 8], &G_row_addr, 8);
      memcpy(&tmp_data[BP_base + i * 8], &B_row_addr, 8);
      memcpy(&tmp_data[rp_base + i * 8], &r_row_addr, 8);
      memcpy(&tmp_data[gp_base + i * 8], &g_row_addr, 8);
      memcpy(&tmp_data[bp_base + i * 8], &b_row_addr, 8);
    }

    return tmp_data;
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
    m_image.save_header(f);
    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        f.put(data[r_base + pix]);
        f.put(data[g_base + pix]);
        f.put(data[b_base + pix]);
      }
    }
  }
};

class Scheme5 : public PhysicalMemory {
private:
  size_t RGBP_base;
  size_t RGB_base;
  size_t rgbp_base;
  size_t rgb_base;

public:
  Scheme5(int f, const Image &image) : PhysicalMemory(f, image) {}

  [[nodiscard]] std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) override {
    const auto channel_size{m_image.w() * m_image.h() * 3};
    const auto index_size{m_image.h() * POINTER_SIZE};

    in_image_base = 0;
    RGBP_base = 0;
    RGB_base = RGBP_base + index_size;
    out_image_base = RGB_base + channel_size;
    rgbp_base = out_image_base;
    rgb_base = rgbp_base + index_size;
    total_size = rgb_base + channel_size;

    std::vector<uint8_t> tmp_data(total_size);

    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        tmp_data[RGB_base + 3 * pix + 0] = raw[pix * 3 + 0];
        tmp_data[RGB_base + 3 * pix + 1] = raw[pix * 3 + 1];
        tmp_data[RGB_base + 3 * pix + 2] = raw[pix * 3 + 2];
      }

      uint64_t RGB_row_addr = RGB_base + i * m_image.w() * 3;
      uint64_t rgb_row_addr = rgb_base + i * m_image.w() * 3;

      memcpy(&tmp_data[RGBP_base + i * 8], &RGB_row_addr, 8);
      memcpy(&tmp_data[rgbp_base + i * 8], &rgb_row_addr, 8);
    }

    return tmp_data;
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
    m_image.save_header(f);
    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        f.put(data[rgb_base + 3 * pix + 0]);
        f.put(data[rgb_base + 3 * pix + 1]);
        f.put(data[rgb_base + 3 * pix + 2]);
      }
    }
  }
};

class Scheme6 : public PhysicalMemory {
private:
  size_t RGBP_base;
  size_t RGB_base;
  size_t rgbp_base;
  size_t rgb_base;

public:
  Scheme6(int f, const Image &image) : PhysicalMemory(f, image) {}

  [[nodiscard]] std::vector<uint8_t>
  load_image(const vector<uint8_t> &raw) override {
    const auto index_size{m_image.h() * POINTER_SIZE};
    const auto channel_size{m_image.w() * m_image.h() * 4};

    RGBP_base = 0;
    RGB_base = RGBP_base + index_size;
    out_image_base = RGB_base + channel_size;
    rgbp_base = out_image_base;
    rgb_base = rgbp_base + index_size;
    total_size = rgb_base + channel_size;

    std::vector<uint8_t> tmp_data(total_size);

    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        size_t base = RGB_base + pix * 4;
        tmp_data[base + 0] = raw[pix * 3 + 0];
        tmp_data[base + 1] = raw[pix * 3 + 1];
        tmp_data[base + 2] = raw[pix * 3 + 2];
        tmp_data[base + 3] = 0;
      }
      uint64_t RGB_row_addr = RGB_base + i * m_image.w() * 4;
      uint64_t rgb_row_addr = rgb_base + i * m_image.w() * 4;
      memcpy(&tmp_data[RGBP_base + i * 8], &RGB_row_addr, 8);
      memcpy(&tmp_data[rgbp_base + i * 8], &rgb_row_addr, 8);
    }

    return tmp_data;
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
    m_image.save_header(f);
    for (int i = 0; i < m_image.h(); i++) {
      for (int j = 0; j < m_image.w(); j++) {
        size_t pix{idx(i, j)};
        size_t base = rgb_base + pix * 4;
        f.put(data[base + 0]);
        f.put(data[base + 1]);
        f.put(data[base + 2]);
      }
    }
  }

  [[nodiscard]] double access_divisor() const noexcept override { return 3.0; }
};

void calc_avg(array<uint64_t, 3> &avg, int counter) {
  avg[0] /= counter;
  avg[1] /= counter;
  avg[2] /= counter;
  avg[0] &= 0x0FF;
  avg[1] &= 0x0FF;
  avg[2] &= 0x0FF;
}

void print_help(const char *bin) {
  // clang-format off
  fprintf(stderr, "usage: %s [options]... [file]\n", bin);
  fprintf(stderr, "          -k  gaussian blur radius\n");
  fprintf(stderr, "          -f   number of frames allowed in LRU buffer\n");
  fprintf(stderr, "          -s   memory storage scheme to choose:\n");
  fprintf(stderr, "               1 = Three static arrays\n");
  fprintf(stderr, "               2 = One static array of chars\n");
  fprintf(stderr, "               3 = One static array of structs\n");
  fprintf(stderr, "               4 = Three dynamic arrays\n");
  fprintf(stderr, "               5 = One dynamic array of char\n");
  fprintf(stderr, "               6 = One dynamic array of struct\n");
  fprintf(stderr, "          file the input file to blur in ppm p6 formar\n");
  // clang-format on
}

[[nodiscard]] std::unique_ptr<PhysicalMemory>
SchemeFactory(scheme_t scheme, int no_frames, const Image &image) {

  switch (scheme) {
  case SCHEME_1:
    return make_unique<Scheme1>(no_frames, image);
  case SCHEME_2:
    return make_unique<Scheme2>(no_frames, image);
  case SCHEME_3:
    return make_unique<Scheme3>(no_frames, image);
  case SCHEME_4:
    return make_unique<Scheme4>(no_frames, image);
  case SCHEME_5:
    return make_unique<Scheme5>(no_frames, image);
  case SCHEME_6:
    return make_unique<Scheme6>(no_frames, image);
  }
  throw std::invalid_argument("SchemeFactory: unknown scheme_t value");
}

int main(int argc, char **argv) {
  int no_frames{32};
  int radius{5};
  scheme_t scheme{SCHEME_1};
  std::string_view filepath{argv[argc - 1]};
  /* parse args */
  if (argc < 2) {
    print_help(argv[0]);
    exit(-1);
  }

  int c;
  while ((c = getopt(argc, argv, "k:f:s:h")) != -1) {
    switch (c) {
    case 'k':
      radius = atoi(optarg);
      continue;
    case 'f':
      no_frames = atoi(optarg);
      continue;
    case 's':
      scheme = static_cast<scheme_t>(atoi(optarg));
      continue;
    case -1:
      break;
    case 'h':
    case '?':
    default:
      print_help(argv[0]);
      exit(-1);
    }
  }

  if (optind < argc)
    filepath = argv[optind];
  else {
    fprintf(stderr, "error: missing input file\n");
    exit(-2);
  }

  cout << "+++ k = " << radius << " f = " << no_frames << endl;

  Image image{filepath};
  MAX_PAGES = image.w() * image.h() * 6 + image.h() * 8 * 6;
  unique_ptr<PhysicalMemory> worker{SchemeFactory(scheme, no_frames, image)};

  for (int i = 0; i < image.h(); i++) {
    for (int j = 0; j < image.w(); j++) {
      int rowstart = max(i - radius, 0);
      int rowend = min(i + radius, image.h() - 1);
      int colstart = max(j - radius, 0);
      int colend = min(j + radius, image.w() - 1);

      array<uint64_t, 3> worker_avg{0, 0, 0};
      int counter = 0;

      for (int row = rowstart; row <= rowend; row++) {
        for (int col = colstart; col <= colend; col++) {
          if (d2(row, col, i, j) <= radius * radius) {
            worker->fetch_pixel(worker_avg, row, col);
            counter++;
          }
        }
      }

      calc_avg(worker_avg, counter);

      worker->write_pixel(worker_avg, i, j);
    }
  }

  worker->save_image("scheme_" + to_string(scheme) + ".ppm");
  worker->print_stats("Scheme " + to_string(scheme) + ": ");
}
