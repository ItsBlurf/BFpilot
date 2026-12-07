#include "ntfs_partitions.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SECTOR 4096u
#define GPT_HEADER_MIN 92u
#define GPT_TABLE_MIN (16u * 1024u)
#define GPT_TABLE_MAX (2u * 1024u * 1024u)
#define MBR_PRIMARY_COUNT 4u
#define MAX_EBR_RECORDS 128u

struct disk {
    bfntfs_read_at read;
    void *context;
    uint64_t sectors;
    unsigned sector;
};

struct lba_range {
    uint64_t first;
    uint64_t last;
};

static uint16_t le16(const unsigned char *p) {
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}

static uint32_t le32(const unsigned char *p) {
    return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static uint64_t le64(const unsigned char *p) {
    return le32(p) | (uint64_t)le32(p + 4) << 32;
}

static uint32_t crc32(const unsigned char *data, size_t size) {
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0);
    }
    return ~crc;
}

static int compare_lba(const void *left, const void *right) {
    const struct lba_range *a = left, *b = right;
    return (a->first > b->first) - (a->first < b->first);
}

static int disjoint(struct lba_range *used, size_t count) {
    qsort(used, count, sizeof(*used), compare_lba);
    for (size_t i = 1; i < count; ++i) {
        if (used[i - 1].last >= used[i].first)
            return -EINVAL;
    }
    return 0;
}

static int ntfs_boot(const struct disk *disk, const unsigned char *boot,
                     uint64_t partition_sectors) {
    if (boot[510] != 0x55 || boot[511] != 0xaa || memcmp(boot + 3, "NTFS    ", 8))
        return -ENOTSUP;
    uint64_t declared = le64(boot + 40);
    if (le16(boot + 11) != disk->sector || !declared || declared > partition_sectors)
        return -EINVAL;
    return 0;
}

static int probe_extent(const struct disk *disk, struct lba_range range,
                        struct bfpilot_ntfs_extent *out) {
    uint64_t sectors = range.last - range.first + 1;
    uint64_t start = range.first * disk->sector;
    unsigned char boot[MAX_SECTOR];
    int rc = disk->read(disk->context, start, boot, disk->sector);
    if (!rc)
        rc = ntfs_boot(disk, boot, sectors);
    if (!rc)
        *out = (struct bfpilot_ntfs_extent){start, sectors * disk->sector};
    return rc;
}

static int gpt_extent(const struct disk *disk, unsigned char *records, uint32_t entries,
                      uint32_t size, struct lba_range usable, unsigned selected,
                      struct bfpilot_ntfs_extent *out) {
    static const unsigned char zero_guid[16];
    static const unsigned char basic_data[16] = {
        0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
        0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7,
    };
    struct lba_range *used = malloc(entries * sizeof(*used));
    if (!used)
        return -ENOMEM;
    int rc = 0, selected_type = 0;
    size_t count = 0;
    struct lba_range match = {0, 0};
    for (uint32_t i = 0; i < entries; ++i) {
        const unsigned char *entry = records + (size_t)i * size;
        if (!memcmp(entry, zero_guid, sizeof(zero_guid)))
            continue;
        struct lba_range range = {le64(entry + 32), le64(entry + 40)};
        if (!memcmp(entry + 16, zero_guid, sizeof(zero_guid)) ||
            range.first < usable.first || range.first > range.last ||
            range.last > usable.last) {
            rc = -EINVAL;
            break;
        }
        used[count++] = range;
        if (i + 1 == selected) {
            selected_type = memcmp(entry, basic_data, sizeof(basic_data)) ? -ENOTSUP : 1;
            match = range;
        }
    }
    if (!rc)
        rc = disjoint(used, count);
    free(used);
    if (rc)
        return rc;
    if (!selected_type)
        return -ENOENT;
    if (selected_type < 0)
        return selected_type;
    return probe_extent(disk, match, out);
}

/* Validate the primary GPT, including both CRCs and all occupied extents. */
static int gpt(const struct disk *disk, unsigned selected, struct bfpilot_ntfs_extent *out) {
    unsigned char header[MAX_SECTOR];
    int rc = disk->read(disk->context, disk->sector, header, disk->sector);
    if (rc)
        return rc;
    if (memcmp(header, "EFI PART", 8) || le32(header + 8) != 0x00010000 ||
        le64(header + 24) != 1 || le64(header + 32) != disk->sectors - 1 ||
        le32(header + 20))
        return -EINVAL;
    uint32_t header_size = le32(header + 12);
    if (header_size < GPT_HEADER_MIN || header_size > disk->sector)
        return -EINVAL;
    uint32_t header_crc = le32(header + 16);
    memset(header + 16, 0, 4);
    if (crc32(header, header_size) != header_crc)
        return -EBADMSG;

    struct lba_range usable = {le64(header + 40), le64(header + 48)};
    uint64_t table = le64(header + 72);
    uint32_t entries = le32(header + 80), size = le32(header + 84);
    if (usable.first > usable.last || usable.last >= disk->sectors - 1 ||
        table < 2 || table >= usable.first ||
        size < 128 || (size & (size - 1)) || !entries || entries > GPT_TABLE_MAX / size)
        return -EINVAL;
    size_t bytes = (size_t)entries * size;
    size_t sectors = (bytes + disk->sector - 1) / disk->sector;
    if (bytes < GPT_TABLE_MIN || sectors > usable.first - table ||
        sectors >= disk->sectors - 1 - usable.last)
        return -EINVAL;
    unsigned char *records = malloc(sectors * disk->sector);
    if (!records)
        return -ENOMEM;
    rc = disk->read(disk->context, table * disk->sector, records, sectors * disk->sector);
    if (!rc && crc32(records, bytes) != le32(header + 88))
        rc = -EBADMSG;
    if (!rc)
        rc = gpt_extent(disk, records, entries, size, usable, selected, out);
    free(records);
    return rc;
}

static int extended_type(unsigned char type) {
    return type == 0x05 || type == 0x0f || type == 0x85;
}

static int empty_entry(const unsigned char *entry) {
    static const unsigned char zero[16];
    return memcmp(entry, zero, sizeof(zero)) == 0;
}

static int ebr_range(const unsigned char *entry, uint64_t base, uint64_t last,
                     struct lba_range *range) {
    uint64_t relative = le32(entry + 8), length = le32(entry + 12);
    if (!relative || relative > last - base || !length || length - 1 > last - base - relative)
        return -EINVAL;
    *range = (struct lba_range){base + relative, base + relative + length - 1};
    return 0;
}

/* Logical data starts relative to its EBR. Links are relative to the extended
 * container. Check the entire chain before touching the selected volume. */
static int ebr(const struct disk *disk, struct lba_range container, unsigned selected,
               struct bfpilot_ntfs_extent *out) {
    struct lba_range used[MAX_EBR_RECORDS * 2], match = {0, 0};
    unsigned partition = MBR_PRIMARY_COUNT, match_type = 0;
    size_t count = 0;
    unsigned char sector[MAX_SECTOR];
    uint64_t current = container.first;
    for (unsigned record = 0; record < MAX_EBR_RECORDS; ++record) {
        for (size_t i = 0; i < count; ++i) {
            if (current >= used[i].first && current <= used[i].last)
                return -EINVAL;
        }
        int rc = disk->read(disk->context, current * disk->sector, sector, disk->sector);
        if (rc)
            return rc;
        const unsigned char *entry = sector + 446;
        const unsigned char *link = entry + 16;
        if (sector[510] != 0x55 || sector[511] != 0xaa ||
            !empty_entry(entry + 32) || !empty_entry(entry + 48))
            return -EINVAL;
        used[count++] = (struct lba_range){current, current};

        if (extended_type(entry[4]) && empty_entry(link)) {
            /* FreeBSD can place a link in the first slot of an otherwise empty EBR. */
            link = entry;
        } else if (!empty_entry(entry)) {
            struct lba_range data;
            if (!entry[4] || extended_type(entry[4]) || entry[4] == 0xee ||
                (entry[0] != 0 && entry[0] != 0x80) ||
                ebr_range(entry, current, container.last, &data))
                return -EINVAL;
            used[count++] = data;
            if (++partition == selected) {
                match = data;
                match_type = entry[4];
            }
        } else if (!empty_entry(link)) {
            return -EINVAL;
        }

        if (empty_entry(link)) {
            rc = disjoint(used, count);
            if (rc)
                return rc;
            if (!match_type)
                return -ENOENT;
            return match_type == 0x07 ? probe_extent(disk, match, out) : -ENOTSUP;
        }
        struct lba_range next;
        if (link[0] || !extended_type(link[4]) ||
            ebr_range(link, container.first, container.last, &next))
            return -EINVAL;
        current = next.first;
    }
    return -ELOOP;
}

static int mbr(const struct disk *disk, const unsigned char *table, unsigned selected,
               struct bfpilot_ntfs_extent *out) {
    struct lba_range used[MBR_PRIMARY_COUNT], match = {0, 0}, extended = {0, 0};
    unsigned count = 0, match_type = 0, extended_count = 0;
    uint64_t protective_size = 0;
    for (unsigned i = 0; i < MBR_PRIMARY_COUNT; ++i) {
        const unsigned char *entry = table + i * 16;
        uint64_t start = le32(entry + 8), count_lba = le32(entry + 12);
        if (!entry[4] && !start && !count_lba)
            continue;
        if (!entry[4] || (entry[0] != 0 && entry[0] != 0x80) ||
            !start || start >= disk->sectors || !count_lba || count_lba > disk->sectors - start)
            return -EINVAL;
        struct lba_range range = {start, start + count_lba - 1};
        used[count++] = range;
        if (entry[4] == 0xee) {
            if (start != 1 || entry[0])
                return -EINVAL;
            protective_size = count_lba;
        }
        if (extended_type(entry[4])) {
            extended = range;
            ++extended_count;
        }
        if (i + 1 == selected) {
            match_type = entry[4];
            match = range;
        }
    }
    if (protective_size) {
        uint64_t expected = disk->sectors - 1;
        if (expected > UINT32_MAX)
            expected = UINT32_MAX;
        if (count != 1 || protective_size != expected)
            return -EINVAL;
        return gpt(disk, selected, out);
    }
    int rc = disjoint(used, count);
    if (rc)
        return rc;
    if (selected > MBR_PRIMARY_COUNT) {
        if (extended_count > 1)
            return -EINVAL;
        return extended_count ? ebr(disk, extended, selected, out) : -ENOENT;
    }
    if (!match_type)
        return -ENOENT;
    if (match_type != 0x07)
        return -ENOTSUP;
    return probe_extent(disk, match, out);
}

int bfpilot_ntfs_partition(bfntfs_read_at read, void *context, uint64_t length,
                          unsigned sector, unsigned partition,
                          struct bfpilot_ntfs_extent *out) {
    if (!read || !out || sector < 512 || sector > MAX_SECTOR || (sector & (sector - 1)) ||
        length / sector < 2 || length % sector)
        return -EINVAL;
    struct disk disk = {read, context, length / sector, sector};
    unsigned char boot[MAX_SECTOR];
    int rc = read(context, 0, boot, sector);
    if (rc)
        return rc;
    if (!partition) {
        rc = ntfs_boot(&disk, boot, disk.sectors);
        if (!rc)
            *out = (struct bfpilot_ntfs_extent){0, length};
        return rc;
    }
    if (boot[510] != 0x55 || boot[511] != 0xaa)
        return -EINVAL;
    return mbr(&disk, boot + 446, partition, out);
}
