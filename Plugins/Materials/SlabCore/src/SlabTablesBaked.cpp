#include "SlabCore/SlabTables.h"

#include <stdexcept>

namespace slab {

	namespace {
#include "SlabTablesBaked.inc"
	}

	const SlabTables& BakedSlabTables() {
		static const SlabTables tables = [] {
			SlabTables t;
			if (t.roughnessCount != SLAB_BAKED_ROUGHNESS || t.sigmaCount != SLAB_BAKED_SIGMA || t.muCount != SLAB_BAKED_MU) {
				throw std::logic_error("SlabTablesBaked.inc does not match SlabTables' axes: run SlabTablesBake");
			}
			t.ggx.resize(size_t(t.roughnessCount) * t.muCount);
			for (size_t i = 0; i < t.ggx.size(); ++i) t.ggx[i] = { kSlabBakedGgx[2 * i], kSlabBakedGgx[2 * i + 1] };
			t.ggxF82.assign(std::begin(kSlabBakedGgxF82), std::end(kSlabBakedGgxF82));
			t.fon.assign(std::begin(kSlabBakedFon), std::end(kSlabBakedFon));
			t.average.resize(t.roughnessCount);
			for (size_t i = 0; i < t.average.size(); ++i) {
				t.average[i] = { kSlabBakedAverage[2 * i], kSlabBakedAverage[2 * i + 1] };
			}
			t.fuzz = BuildFuzzTable(t.fuzzRoughnessCount, t.fuzzMuCount);
			return t;
		}();
		return tables;
	}

} // namespace slab
