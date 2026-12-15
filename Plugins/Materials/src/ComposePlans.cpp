#include "Materials/ComposePlans.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "SlabCore/SlabFit.h"
#include "SlabCore/SlabTables.h"

namespace materials {

	namespace {

		// The shape with weights that keep every node: half of each Mix side and of a Layer's top, all of its bottom. A fit shape's
		// weights are the compile's and may be 0; storage prunes closures of weight 0, so the stored shape is the one with all.
		slab::NormalForm NominalWeights(slab::NormalForm form) {
			std::vector<bool> set(form.splits.size(), false);
			for (slab::NormalFormClosure &c : form.closures) {
				double w = 1.0;
				for (const slab::NormalFormStep &step : c.path) {
					if (step.split < form.splits.size() && !set[step.split]) {
						form.splits[step.split].weight = w;
						set[step.split] = true;
					}
					const bool layer = step.split < form.splits.size() && form.splits[step.split].kind == slab::SplitKind::Layer;
					w *= layer && step.side == 1u ? 1.0 : 0.5;
				}
				c.weight = w;
			}
			return form;
		}

		uint32_t FitOpWord(const slab::FitOp &op) { return static_cast<uint32_t>(op.kind) | (op.first << 8) | (op.second << 16); }

	} // namespace

	bool ComposeKeyOf(const slab::EncodedSurface &encoded, const slab::RecordSurface &decoded, uint32_t op, ComposeKey &key) {
		if (encoded.record.empty()) return false;
		const slab::RecordHeader header = slab::DecodeRecordHeader(encoded.header);
		const size_t n = decoded.form.closures.size();
		if (n == 0 || n > slab::kRecordMaxClosures) return false;
		key.shape = encoded.record[0];
		key.flags = static_cast<uint32_t>(n) | (header.extraBases << 3) | ((op & 1u) << 5);
		std::vector<slab::Vec3> normals;
		for (size_t i = 0; i < n; ++i) {
			const slab::Vec3 normal = i < decoded.extras.size() ? decoded.extras[i].normal : slab::Vec3{ 0.0, 0.0, 1.0 };
			uint32_t label = 0;
			while (label < normals.size() && !(normals[label].x == normal.x && normals[label].y == normal.y && normals[label].z == normal.z)) ++label;
			if (label == normals.size()) normals.push_back(normal);
			const bool medium = decoded.form.closures[i].parameters.hasMedium;
			const bool glint = i < decoded.extras.size() && decoded.extras[i].HasGlint();
			key.flags |= ((medium ? 1u : 0u) | (glint ? 2u : 0u) | ((std::min)(label, 3u) << 2)) << (6u + 4u * static_cast<uint32_t>(i));
		}
		// The extension table word as the encoder writes it (materialOverlayCompose.hlsl's MaterialsTreeExtensionTable): the
		// extensions' closures and kinds in storage order, when the record has the table.
		key.table = 0;
		if (header.extensionTable) {
			uint32_t entries = 0;
			for (size_t i = 0; i < n && i < decoded.extras.size(); ++i) {
				for (const slab::RecordExtension &e : decoded.extras[i].extensions) {
					key.table |= (static_cast<uint32_t>(i) | (static_cast<uint32_t>(e.kind) << 2)) << (3u + 7u * entries);
					++entries;
				}
			}
			key.table |= entries;
		}
		return true;
	}

	std::vector<ComposePlan> ProgramComposePlans(const slab::mg::Program &program, uint32_t source, const slab::NormalForm &sourceShape) {
		std::vector<ComposePlan> out;
		if (!program.fitted || program.fits.empty() || program.fitShape.closures.empty()) return out;
		const slab::mg::ProgramFit &fit = program.fits.front();
		// The stored surface: the shape fitted with the high preset's plan, encoded as the kernel stores it (one normal per basis,
		// extensions with neutral payloads), then decoded as the compose pass decodes it (canonical order, the decoder's node ids).
		slab::RecordSurface surface;
		try {
			surface.form = slab::ApplyFitPlan(slab::BakedSlabTables(), NominalWeights(program.fitShape), fit.plan);
		} catch (const std::exception &) {
			return out;
		}
		for (const slab::NormalFormClosure &c : surface.form.closures) {
			slab::RecordClosureExtras extras;
			const double tilt = 0.25 * static_cast<double>(c.basis);
			const double length = std::sqrt(1.0 + tilt * tilt);
			extras.normal = { tilt / length, 0.0, 1.0 / length };
			for (const slab::ExtensionKind kind : c.extensions) {
				slab::RecordExtension e;
				e.kind = kind;
				extras.extensions.push_back(e);
			}
			surface.extras.push_back(extras);
		}
		slab::EncodedSurface encoded;
		slab::RecordSurface decoded;
		try {
			encoded = slab::EncodeSurface(slab::CanonicalSurface(surface));
			if (encoded.record.empty()) return out; // a simple pixel: composing one slab over it is within any budget
			decoded = slab::DecodeSurface(encoded.header, encoded.guide, encoded.record);
		} catch (const std::exception &) {
			return out;
		}
		// The planner reads the decoded closures' shape annotations: their basis labels and extensions.
		{
			std::vector<slab::Vec3> normals;
			for (size_t i = 0; i < decoded.form.closures.size(); ++i) {
				const slab::Vec3 normal = i < decoded.extras.size() ? decoded.extras[i].normal : slab::Vec3{ 0.0, 0.0, 1.0 };
				uint32_t label = 0;
				while (label < normals.size() && !(normals[label].x == normal.x && normals[label].y == normal.y && normals[label].z == normal.z)) ++label;
				if (label == normals.size()) normals.push_back(normal);
				decoded.form.closures[i].basis = label;
				decoded.form.closures[i].extensions = {};
				if (i < decoded.extras.size()) {
					for (const slab::RecordExtension &e : decoded.extras[i].extensions) decoded.form.closures[i].extensions.Add(e.kind);
				}
			}
		}
		for (const slab::OverlayOperator op : { slab::OverlayOperator::MixOver, slab::OverlayOperator::LayerOver }) {
			ComposePlan plan;
			plan.source = source;
			if (!ComposeKeyOf(encoded, decoded, static_cast<uint32_t>(op), plan.key)) continue;
			const slab::FitPlan fitted = slab::PlanOverlayFit(decoded.form, sourceShape, op, fit.budget);
			if (!fitted.withinBudget) continue;
			uint32_t sinks = 0;
			for (const slab::FitOp &o : fitted.ops) {
				sinks += o.kind == slab::FitOpKind::Sink ? 1u : 0u;
				plan.ops.push_back(FitOpWord(o));
			}
			if (sinks > kComposeMaxSinks) continue;
			out.push_back(std::move(plan));
		}
		return out;
	}

	std::vector<uint32_t> ComposePlanTable(std::span<const ComposePlan> plans, const slab::FitBudget &budget) {
		std::vector<const ComposePlan *> unique;
		for (const ComposePlan &p : plans) {
			const bool seen = std::any_of(unique.begin(), unique.end(), [&](const ComposePlan *u) { return u->key == p.key && u->source == p.source; });
			if (!seen) unique.push_back(&p);
		}
		std::vector<uint32_t> table{ static_cast<uint32_t>(unique.size()), budget.closures, budget.covers, budget.recordBytes };
		uint32_t opsAt = kComposeTableHeaderWords + kComposeEntryWords * static_cast<uint32_t>(unique.size());
		for (const ComposePlan *p : unique) {
			if (p->ops.size() > 0xFFFFu) throw std::length_error("ComposePlanTable: a plan past 65535 ops");
			table.insert(table.end(), { p->key.shape, p->key.flags, p->source, opsAt | (static_cast<uint32_t>(p->ops.size()) << 16), p->key.table });
			opsAt += static_cast<uint32_t>(p->ops.size());
		}
		if (opsAt > 0xFFFFu) throw std::length_error("ComposePlanTable: past 65535 words");
		for (const ComposePlan *p : unique) table.insert(table.end(), p->ops.begin(), p->ops.end());
		return table;
	}

} // namespace materials
