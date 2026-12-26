#include "texture_snapshot_source.h"
#include <cstdio>
#include <cstdlib>
static void check(bool ok, const char* message) {
  if (!ok) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

static void enumerate_draws(bool check_lifetime) {
  enum { Draw, PaddedStart, PaddedTail, ChangeImage, ChangePalette, Age, Clear, Count };
  constexpr int bound = 5, traces = 7 * 7 * 7 * 7 * 7;
  struct Retained {
    std::shared_ptr<const gx::TextureSnapshot> snapshot;
    std::vector<uint8_t> image, palette;
  };
  for (int trace = 0; trace < traces; ++trace) {
    gx::TextureSnapshotCache cache;
    std::vector<uint8_t> ram{13, 19, 23, 29}, palette{31, 37};
    std::vector<Retained> pending;
    uint64_t fifo_batch = 1, palette_version = 1;
    int encoded = trace;
    for (int step = 0; step < bound; ++step, encoded /= Count) {
      const int action = encoded % Count;
      switch (action) {
        case Draw:
        case PaddedStart:
        case PaddedTail: {
          const bool padded = action != Draw;
          const size_t offset = action == PaddedTail ? 2 : 0;
          const size_t total = padded ? 6 : ram.size();
          std::vector<uint8_t> expected(ram.begin() + offset, ram.end());
          expected.resize(total);
          auto snapshot = padded
            ? gx::capture_padded_texture(cache, ram.data() + offset, ram.size() - offset, total,
                                         palette.data(), palette.size(), palette_version)
            : cache.capture(ram.data(), total, palette.data(), palette.size(), fifo_batch, palette_version);
          if (!check_lifetime) {
            // A draw captures the source's current texels and palette, with zero bytes beyond RAM.
            check(snapshot->image == expected && snapshot->palette == palette, "draw captured stale bytes");
          }
          pending.push_back({std::move(snapshot), std::move(expected), palette});
          break;
        }
        case ChangeImage:
          ++ram[3];
          ++fifo_batch;  // the simulation can write before the next native FIFO batch
          break;
        case ChangePalette:
          ++palette[0];
          ++palette_version;
          break;
        case Age: cache.end_frame(); break;
        case Clear: cache.clear(); break;
      }
      if (check_lifetime) {
        // A draw already queued owns its bytes through source mutations, eviction, and cache clear.
        for (const auto& draw : pending)
          check(draw.snapshot->image == draw.image && draw.snapshot->palette == draw.palette,
                "a retained draw changed after capture");
      }
    }
  }
  std::printf("%d texture traces of length %d\n", traces, bound);
}

int main(int argc, char** argv) {
  if (argc == 2) {
    if (std::strcmp(argv[1], "draw-bytes") == 0) enumerate_draws(false);
    else if (std::strcmp(argv[1], "retained-bytes") == 0) enumerate_draws(true);
    else return 2;
    return 0;
  }
  gx::TextureSnapshotCache cache;
  std::vector<uint8_t> image(96, 0), palette(512, 0);
  palette[0] = 0xf8; // RGB565 red
  auto first = cache.capture(image.data(), image.size(), palette.data(), palette.size());
  check(cache.capture(image.data(), image.size(), palette.data(), palette.size()) == first, "deduplication failed");
  palette[0] = 0x07; palette[1] = 0xe0; // green, same palette address
  auto second = cache.capture(image.data(), image.size(), palette.data(), palette.size());
  image[80] = 17; // change a later mip without changing level zero
  auto third = cache.capture(image.data(), image.size(), palette.data(), palette.size());
  check(first != second && second != third, "different palette or mip was reused");
  std::vector<uint8_t> versioned(4096, 3);
  auto stable = cache.capture(versioned.data(), versioned.size(), nullptr, 0, 10, 0);
  check(cache.capture(versioned.data(), versioned.size(), nullptr, 0, 10, 0) == stable,
        "unchanged RAM generation did not reuse the snapshot");
  versioned[2048] = 4;
  check(cache.capture(versioned.data(), versioned.size(), nullptr, 0, 11, 0) != stable,
        "changed RAM generation did not revalidate source bytes");
  // Both end-of-RAM sources pad to the same size and use the same palette in one flush.
  std::vector<uint8_t> ram_tail(64, 0);
  ram_tail[0] = 1;
  ram_tail[32] = 2;
  auto expected_first = ram_tail;
  expected_first.resize(128);
  std::vector<uint8_t> expected_second(128, 0);
  expected_second[0] = 2;
  const auto padded_first = gx::capture_padded_texture(cache, ram_tail.data(), 64, 128, palette.data(), palette.size(), 1);
  const auto padded_second = gx::capture_padded_texture(cache, ram_tail.data() + 32, 32, 128, palette.data(), palette.size(), 1);
  check(padded_first != padded_second && padded_first->image == expected_first && padded_second->image == expected_second,
        "padded snapshots lost distinct texels");
  check(gx::capture_padded_texture(cache, ram_tail.data() + 32, 32, 128, palette.data(), palette.size(), 1) == padded_second &&
        gx::capture_padded_texture(cache, ram_tail.data(), 64, 128, palette.data(), palette.size(), 1) == padded_first,
        "identical padded texels did not deduplicate");
  std::vector<uint8_t> red, green;
  gx::decode_texture(first->image.data(), 8, 4, 9, first->palette.data(), 1, red);
  gx::decode_texture(second->image.data(), 8, 4, 9, second->palette.data(), 1, green);
  check(red[0] == 255 && red[1] == 0 && green[0] == 0 && green[1] == 255, "deferred palette decode corrupted");
  cache.clear(); image.clear(); palette.clear();
  check(first->image[80] == 0 && third->image[80] == 17, "source mutation or cache clear changed retained draw");
  check(gx::texture_mip_count(8, 4, 17) == 4, "mip count exceeded 1x1");
  check(gx::texture_chain_bytes(8, 4, 9, 4) == 128, "mip blocks have incorrect size");
  std::puts("deferred palette, mip, ownership and deduplication checks passed");
}
