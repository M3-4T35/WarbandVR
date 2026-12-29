#pragma once
// Filtre d'appartenance sans verrou pour des pointeurs (filtre de Bloom à une fonction de hachage).
// MayContain ne renvoie jamais false pour un pointeur ajouté depuis le dernier Clear ; il peut
// renvoyer true à tort (collision), d'où une vérification exacte ensuite, sous verrou.
// Sert aux hooks appelés pour chaque personnage : le cas courant (pointeur absent) ne coûte qu'une
// lecture atomique.
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace util {

class PointerFilter {
public:
    void Add(const void* p)
    {
        const size_t b = Bit(p);
        bits_[b >> 6].fetch_or(1ull << (b & 63), std::memory_order_relaxed);
    }
    bool MayContain(const void* p) const
    {
        const size_t b = Bit(p);
        return (bits_[b >> 6].load(std::memory_order_relaxed) >> (b & 63)) & 1;
    }
    void Clear()
    {
        for (auto& w : bits_)
            w.store(0, std::memory_order_relaxed);
    }

private:
    static constexpr size_t kBits = 4096;
    static size_t Bit(const void* p)
    {
        // Les objets du moteur sont alignés et souvent alloués en série (adresses en progression
        // régulière) : une simple multiplication les regroupait (14 faux positifs pour 3 attendus au
        // test). Finaliseur de MurmurHash3 : tous les bits de l'adresse comptent.
        uint64_t v = reinterpret_cast<uintptr_t>(p);
        v ^= v >> 33;
        v *= 0xFF51AFD7ED558CCDull;
        v ^= v >> 33;
        v *= 0xC4CEB9FE1A85EC53ull;
        v ^= v >> 33;
        return static_cast<size_t>(v) & (kBits - 1);
    }
    std::atomic<uint64_t> bits_[kBits / 64]{};
};

} // namespace util
