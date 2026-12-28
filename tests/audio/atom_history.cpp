#include "../../tools/bench/atom_mic/main/history.h"
#include <cassert>
#include <optional>

namespace {
using namespace history;

enum class Fault { none, write, commit, read, missing, mismatch };

struct Store {
    std::array<std::optional<Words>, slots> disk{};
    Fault fault{};
    unsigned writes{}, commits{}, reads{};
    unsigned pending = slots;
    Words staged{};

    bool write(unsigned slot, const Words& data) {
        ++writes;
        assert(slot < slots && pending == slots);
        if (fault == Fault::write) return false;
        pending = slot;
        staged = data;
        return true;
    }
    bool commit() {
        ++commits;
        assert(pending < slots);
        if (fault == Fault::commit) return false;
        disk[pending] = staged;
        pending = slots;
        return true;
    }
    Fetch read(unsigned slot, Words& out) {
        ++reads;
        assert(slot < slots && pending == slots);
        if (fault == Fault::read) return Fetch::error;
        if (fault == Fault::missing || !disk[slot]) return Fetch::empty;
        out = *disk[slot];
        if (fault == Fault::mismatch) ++out[5]; // A different but still valid reading.
        return Fetch::found;
    }
};

Reading sample(unsigned id) {
    return {{10000, 10000 + id % 40, 10000}, int(id % 100) - 10};
}

void check(const Journal& journal, unsigned latest) {
    assert(journal.size() == (latest < slots ? latest : slots));
    for (unsigned ago = 0; ago < journal.size(); ++ago) {
        const auto* e = journal.at(ago);
        const auto wanted = sample(latest - ago);
        assert(e && e->id == latest - ago);
        assert(e->value.hz100 == wanted.hz100 && e->value.delta10 == wanted.delta10);
    }
    assert(!journal.at(journal.size()) && !journal.at(UINT32_MAX));
}

void boundaries() {
    assert(comparable({{9000, 9050, 9010}}));
    assert(comparable({{11000, 11000, 11000}}));
    assert(!comparable({{10000, 10051, 10000}}));
    assert(!comparable({{8999, 9000, 9000}}));
    assert(!comparable({{11000, 11000, 11001}}));
    assert(!comparable({}));
    for (const Reading& r : {Reading{}, Reading{{9000, 0, 11000}},
                             Reading{{10000, 10051, 10000}},
                             Reading{{9000, 9050, 9010}, -1800},
                             Reading{{11000, 10950, 11000}, 1800}}) {
        Store store;
        Journal journal, reboot;
        assert(journal.save(store, r) && reboot.load(store));
        const auto* entry = reboot.at(0);
        assert(entry && entry->value.hz100 == r.hz100 && entry->value.delta10 == r.delta10);
    }
    for (const Reading& r : {Reading{{8999, 0, 0}}, Reading{{0, 11001, 0}},
                             Reading{{0, 0, UINT32_MAX}}, Reading{{0, 10000, 10000}, 1},
                             Reading{{10000, 10051, 10000}, -1},
                             Reading{{9000, 9000, 9000}, -1801},
                             Reading{{11000, 11000, 11000}, 1801}}) {
        Store store;
        Journal journal;
        assert(!journal.keep(r) && !journal.save(store, r));
        assert(!store.writes && !journal.size());
    }
}

void mixed_readings() {
    const Reading beat{{9960,10000,0},0,250};
    const Reading uncertain{{9980,9980,9980},0,0,true};
    assert(!comparable(beat) && !comparable(uncertain));
    for (const Reading& invalid : {Reading{{9300,9400,0},1,100}, Reading{{9300,9400,0},0,100,true},
                                   Reading{{9300,9300,9300},1,0,true},
                                   Reading{{0,9400,0},0,100}, Reading{{9400,9300,0},0,100},
                                   Reading{{9300,9400,9500},0,100}, Reading{{9300,9400,0},0,250},
                                   Reading{{9300,9400,0},0,UINT32_MAX}}) {
        Store store;
        Journal journal;
        assert(!journal.keep(invalid) && !journal.save(store, invalid) && !store.writes);
    }
    Store store;
    Journal current, reboot;
    // The old HUM3 layout must work alongside both new records.
    store.disk[1] = Words{0x334d5548,1,9000,9025,9050,1812};
    assert(current.load(store) && current.at(0)->value.delta10 == 12);
    for (unsigned i = 2; i <= 2*slots; ++i) {
        const Reading value = i%3 == 2 ? beat : i%3 == 0 ? uncertain : sample(i);
        assert(current.save(store,value) && reboot.load(store));
        const auto& restored = reboot.at(0)->value;
        assert(restored.hz100 == value.hz100 && restored.delta10 == value.delta10);
        assert(restored.period100 == value.period100 && restored.uncertain == value.uncertain);
        if (i == 3) assert(reboot.at(2)->value.delta10 == 12);
    }
    assert(reboot.at(1)->value.uncertain && reboot.at(2)->value.period100 == 250);
    auto reject = [&](unsigned id, unsigned word, unsigned bad) {
        auto damaged = store;
        (*damaged.disk[id % slots])[word] = bad;
        assert(!reboot.load(damaged) && reboot.at(0)->id == 2*slots);
    };
    reject(14,2,10000); // Equal peaks.
    reject(14,4,9300);  // Third frequency in a pair.
    reject(14,5,0);
    reject(14,5,100);   // Wrong period for a 0.4 Hz gap.
    reject(15,5,1800);  // A MIX1 record must not carry a delta.
}

void companions() {
    // Previous releases' records can stay in place beside the new format.
    Store store;
    Journal current, reboot;
    store.disk[1] = Words{0x334d5548,1,9000,9025,9050,1812};
    store.disk[2] = Words{0x52494150,2,9300,9400,0,100};
    store.disk[3] = Words{0x3158494d,3,9980,9980,9980,0};
    assert(current.load(store));
    for (unsigned i = 4; i <= 3*slots; ++i) {
        const hum::Companions extra{i%3 != 0, i%3 != 1};
        const int change = i%2 ? -1800 : 1800;
        const Reading value{{9300,9300,9300},change,0,false,extra};
        assert(current.save(store,value) && reboot.load(store));
        const auto& restored = reboot.at(0)->value;
        assert(restored.hz100 == value.hz100 && restored.delta10 == change);
        assert(restored.companions.half == extra.half && restored.companions.twice == extra.twice);
        if (i == 4) {
            assert(reboot.at(1)->value.uncertain && reboot.at(2)->value.period100 == 100);
            assert(reboot.at(3)->value.delta10 == 12);
        }
    }
    for (const auto& bad : {Reading{{9300,9300,9300},0,0,true}, Reading{{9300,9400,0},0,100},
                            Reading{{9300,0,9300}}, Reading{{9300,9300,9400}}}) {
        auto entry = bad;
        entry.companions = {true, true};
        assert(!current.keep(entry) && !current.save(store,entry));
    }
    assert(store.writes == 3*slots-3 && reboot.size() == slots);
    for (auto payload : {0u, 1800u, 0x1000u+3601, 0x4000u+0x2000, UINT32_MAX}) {
        auto damaged = store;
        (*damaged.disk[0])[5] = payload;
        assert(!reboot.load(damaged) && reboot.at(0)->id == 3*slots);
    }
    (*store.disk[0])[3] = 0;
    (*store.disk[0])[5] = 0x1000u+1800; // Zero delta cannot excuse a missing anchor.
    assert(!reboot.load(store));
}

void rotation() {
    Journal ram, persistent;
    Store store;
    check(ram, 0);
    assert(persistent.load(store) && store.reads == slots);
    for (unsigned id = 1; id <= 3 * slots + 1; ++id) {
        assert(ram.keep(sample(id)) && persistent.save(store, sample(id)));
        check(ram, id);
        check(persistent, id);
        Journal reboot;
        assert(reboot.load(store));
        check(reboot, id);
        persistent = reboot;
    }
    Store empty;
    assert(persistent.load(empty));
    check(persistent, 0);
}

void corruption() {
    auto reject = [](Store store) {
        Journal prior;
        assert(prior.keep(sample(1)) && !prior.load(store));
        check(prior, 1);
    };
    Store store;
    Journal journal;
    for (unsigned id = 1; id <= 2 * slots; ++id) {
        assert(journal.save(store, sample(id)));
        if (id == 3) {
            Store incomplete = store;
            incomplete.disk[1].reset(); // A short sequence must start at 1.
            reject(incomplete);
        }
    }
    Store damaged = store;
    damaged.fault = Fault::read;
    reject(damaged);
    damaged = store;
    damaged.disk[5].reset();
    reject(damaged);
    auto corrupt = [&](unsigned field, std::uint32_t data) {
        Store copy = store;
        (*copy.disk[0])[field] = data;
        reject(copy);
    };
    corrupt(0, 2);            // Wrong version.
    corrupt(1, 0);
    corrupt(1, 17);           // Wrong slot.
    damaged = store;
    (*damaged.disk[7])[1] = 7; // Same slot but obsolete generation, missing 15.
    reject(damaged);
    corrupt(2, 8999);
    corrupt(3, 11001);
    corrupt(4, 0);            // Missing candidate with nonzero delta.
    corrupt(4, 10051);
    corrupt(5, 3601);
}

void powerLoss() {
    Store seed;
    Journal full;
    for (unsigned id = 1; id <= slots; ++id) assert(full.save(seed, sample(id)));
    for (Fault fault : {Fault::write, Fault::commit, Fault::read, Fault::missing, Fault::mismatch}) {
        Journal journal = full;
        Store store{seed.disk, fault};
        assert(!journal.save(store, sample(slots + 1)));
        check(journal, slots);
        const bool committed = fault != Fault::write && fault != Fault::commit;
        assert(store.writes == 1 && store.commits == unsigned(fault != Fault::write));
        assert(store.reads == unsigned(committed));

        // Reboot discards staging. A committed record can survive even
        // when the caller could not confirm it by reading it back.
        Store recovered{store.disk};
        Journal reboot;
        assert(reboot.load(recovered));
        check(reboot, committed ? slots + 1 : slots);
    }
}

void overflow() {
    Store store;
    Journal seed;
    for (unsigned i = 0; i < slots; ++i) {
        const auto id = UINT32_MAX - slots + i;
        assert(seed.save(store, sample(id)));
    }
    const auto records = store.disk;
    for (unsigned i = 0; i < slots; ++i) {
        const auto id = UINT32_MAX - slots + i;
        store.disk[id % slots] = records[(i + 1) % slots];
        (*store.disk[id % slots])[1] = id;
    }
    Journal journal, reboot;
    assert(journal.load(store) && journal.save(store, sample(UINT32_MAX)));
    assert(reboot.load(store));
    assert(!reboot.keep({}) && !reboot.save(store, {}));
    assert(store.writes == slots + 1);
    check(reboot, UINT32_MAX);
}
}

int main() {
    boundaries();
    mixed_readings();
    companions();
    rotation();
    corruption();
    powerLoss();
    overflow();
}
