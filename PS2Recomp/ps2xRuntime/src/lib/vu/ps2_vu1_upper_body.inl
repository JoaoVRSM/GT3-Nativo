// Generated inline implementation derived from ps2_vu1_upper.cpp for single-TU inlining.
namespace
{
    inline int32_t vuFloatToInt(float value, float scale)
    {
        const double scaled = static_cast<double>(value) * static_cast<double>(scale);
        if (scaled >= static_cast<double>(std::numeric_limits<int32_t>::max()))
            return std::numeric_limits<int32_t>::max();
        if (scaled <= static_cast<double>(std::numeric_limits<int32_t>::min()))
            return std::numeric_limits<int32_t>::min();
        return static_cast<int32_t>(scaled);
    }

#if defined(PS2_VU1_HAS_SSE2)
    inline __m128 vuBroadcastNormalized(const float *ptr) noexcept
    {
        return normalizeVf4Vec(_mm_set1_ps(*ptr));
    }

    inline __m128 vuFloatToIntVec(__m128 vvs, float scale) noexcept
    {
        const __m128 scaled = (scale == 1.0f) ? vvs : _mm_mul_ps(vvs, _mm_set1_ps(scale));
        const __m128i truncVal = _mm_cvttps_epi32(scaled);
        const __m128i posOverflow = _mm_castps_si128(_mm_cmpge_ps(scaled, _mm_set1_ps(2147483648.0f)));
        return _mm_castsi128_ps(_mm_xor_si128(truncVal, posOverflow));
    }
#endif
}

VU1_FORCE_INLINE void VU1Interpreter::execUpperImpl(uint32_t instr, float *vfDstOverride, float *accDstOverride)
{
    m_currentUpperInstruction = instr;
    const uint8_t op = static_cast<uint8_t>(instr & 0x3Fu);
    if (op >= 0x3Cu)
    {
        const uint8_t specialCheck = static_cast<uint8_t>((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
        if (specialCheck == 0x2Fu || specialCheck == 0x30u)
            return; // NOP
    }

    const uint8_t dest = DEST(instr);
    const uint8_t ft = FT(instr);
    const uint8_t fs = FS(instr);
    const uint8_t fd = FD(instr);

    float *vd = vfDstOverride ? vfDstOverride : m_state.vf[fd];
    float *accTarget = accDstOverride ? accDstOverride : m_state.acc;

#if defined(PS2_VU1_HAS_SSE2)
    auto emitAddSub = [&](float *dst, __m128 left, __m128 right, bool sub)
    {
        const __m128 vr = sub ? _mm_sub_ps(left, right) : _mm_add_ps(left, right);
        finishFmacFastVec(dst, vr, dest, FmacFastKind::AddSub, _mm_setzero_ps(), left, right);
    };
    auto emitMul = [&](float *dst, __m128 left, __m128 right)
    {
        const __m128 vr = _mm_mul_ps(left, right);
        finishFmacFastVec(dst, vr, dest, FmacFastKind::Mul, _mm_setzero_ps(), left, right);
    };
    auto emitMaddSub = [&](float *dst, __m128 left, __m128 right, bool sub)
    {
        const __m128 vacc = loadNormalizedVf4Vec(m_state.acc);
        const __m128 vp = _mm_mul_ps(left, right);
        const __m128 vr = sub ? _mm_sub_ps(vacc, vp) : _mm_add_ps(vacc, vp);
        finishFmacFastVec(dst, vr, dest, FmacFastKind::MaddSub, vp, left, right);
    };

    if (op <= 0x2Fu)
    {
        const __m128 vvs = loadNormalizedVf4Vec(m_state.vf[fs]);
        switch (op)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: // ADDbc
            emitAddSub(vd, vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u]), false);
            return;
        case 0x04: case 0x05: case 0x06: case 0x07: // SUBbc
            emitAddSub(vd, vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u]), true);
            return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: // MADDbc
            emitMaddSub(vd, vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u]), false);
            return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: // MSUBbc
            emitMaddSub(vd, vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u]), true);
            return;
        case 0x10: case 0x11: case 0x12: case 0x13: // MAXbc
            applyDestVec(vd, _mm_max_ps(vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u])), dest);
            return;
        case 0x14: case 0x15: case 0x16: case 0x17: // MINIbc
            applyDestVec(vd, _mm_min_ps(vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u])), dest);
            return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: // MULbc
            emitMul(vd, vvs, vuBroadcastNormalized(&m_state.vf[ft][op & 3u]));
            return;
        case 0x1C: // MULq
            emitMul(vd, vvs, vuBroadcastNormalized(&m_state.q));
            return;
        case 0x1D: // MAXi
            applyDestVec(vd, _mm_max_ps(vvs, vuBroadcastNormalized(&m_state.i)), dest);
            return;
        case 0x1E: // MULi
            emitMul(vd, vvs, vuBroadcastNormalized(&m_state.i));
            return;
        case 0x1F: // MINIi
            applyDestVec(vd, _mm_min_ps(vvs, vuBroadcastNormalized(&m_state.i)), dest);
            return;
        case 0x20: // ADDq
            emitAddSub(vd, vvs, vuBroadcastNormalized(&m_state.q), false);
            return;
        case 0x21: // MADDq
            emitMaddSub(vd, vvs, vuBroadcastNormalized(&m_state.q), false);
            return;
        case 0x22: // ADDi
            emitAddSub(vd, vvs, vuBroadcastNormalized(&m_state.i), false);
            return;
        case 0x23: // MADDi
            emitMaddSub(vd, vvs, vuBroadcastNormalized(&m_state.i), false);
            return;
        case 0x24: // SUBq
            emitAddSub(vd, vvs, vuBroadcastNormalized(&m_state.q), true);
            return;
        case 0x25: // MSUBq
            emitMaddSub(vd, vvs, vuBroadcastNormalized(&m_state.q), true);
            return;
        case 0x26: // SUBi
            emitAddSub(vd, vvs, vuBroadcastNormalized(&m_state.i), true);
            return;
        case 0x27: // MSUBi
            emitMaddSub(vd, vvs, vuBroadcastNormalized(&m_state.i), true);
            return;
        case 0x28: // ADD
            emitAddSub(vd, vvs, loadNormalizedVf4Vec(m_state.vf[ft]), false);
            return;
        case 0x29: // MADD
            emitMaddSub(vd, vvs, loadNormalizedVf4Vec(m_state.vf[ft]), false);
            return;
        case 0x2A: // MUL
            emitMul(vd, vvs, loadNormalizedVf4Vec(m_state.vf[ft]));
            return;
        case 0x2B: // MAX
            applyDestVec(vd, _mm_max_ps(vvs, loadNormalizedVf4Vec(m_state.vf[ft])), dest);
            return;
        case 0x2C: // SUB
            emitAddSub(vd, vvs, loadNormalizedVf4Vec(m_state.vf[ft]), true);
            return;
        case 0x2D: // MSUB
            emitMaddSub(vd, vvs, loadNormalizedVf4Vec(m_state.vf[ft]), true);
            return;
        case 0x2E: // OPMSUB
        {
            alignas(16) float vs[4];
            alignas(16) float vt[4];
            alignas(16) float acc[4];
            alignas(16) float result[4];
            _mm_store_ps(vs, vvs);
            _mm_store_ps(vt, loadNormalizedVf4Vec(m_state.vf[ft]));
            _mm_store_ps(acc, loadNormalizedVf4Vec(m_state.acc));
            result[0] = acc[0] - vs[1] * vt[2];
            result[1] = acc[1] - vs[2] * vt[0];
            result[2] = acc[2] - vs[0] * vt[1];
            result[3] = 0.0f;
            applyFmacDest(vd, result, dest);
            return;
        }
        case 0x2F: // MINI
            applyDestVec(vd, _mm_min_ps(vvs, loadNormalizedVf4Vec(m_state.vf[ft])), dest);
            return;
        }
    }

    // Upper special group (low op 0x3C..0x3F).
    if (op >= 0x3Cu)
    {
        const uint8_t specialOp = static_cast<uint8_t>((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
        float *vtDest = vfDstOverride ? vfDstOverride : m_state.vf[ft];

        switch (specialOp)
        {
        case 0x00: case 0x01: case 0x02: case 0x03: // ADDAbc
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.vf[ft][specialOp & 3u]), false);
            return;
        case 0x04: case 0x05: case 0x06: case 0x07: // SUBAbc
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.vf[ft][specialOp & 3u]), true);
            return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: // MADDAbc
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.vf[ft][specialOp & 3u]), false);
            return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: // MSUBAbc
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.vf[ft][specialOp & 3u]), true);
            return;
        case 0x10: // ITOF0
            applyDestVec(vtDest, _mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(m_state.vf[fs]))), dest);
            return;
        case 0x11: // ITOF4
            applyDestVec(vtDest, _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(m_state.vf[fs]))), _mm_set1_ps(1.0f / 16.0f)), dest);
            return;
        case 0x12: // ITOF12
            applyDestVec(vtDest, _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(m_state.vf[fs]))), _mm_set1_ps(1.0f / 4096.0f)), dest);
            return;
        case 0x13: // ITOF15
            applyDestVec(vtDest, _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i *>(m_state.vf[fs]))), _mm_set1_ps(1.0f / 32768.0f)), dest);
            return;
        case 0x14: // FTOI0
            applyDestVec(vtDest, vuFloatToIntVec(loadNormalizedVf4Vec(m_state.vf[fs]), 1.0f), dest);
            return;
        case 0x15: // FTOI4
            applyDestVec(vtDest, vuFloatToIntVec(loadNormalizedVf4Vec(m_state.vf[fs]), 16.0f), dest);
            return;
        case 0x16: // FTOI12
            applyDestVec(vtDest, vuFloatToIntVec(loadNormalizedVf4Vec(m_state.vf[fs]), 4096.0f), dest);
            return;
        case 0x17: // FTOI15
            applyDestVec(vtDest, vuFloatToIntVec(loadNormalizedVf4Vec(m_state.vf[fs]), 32768.0f), dest);
            return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: // MULAbc
            emitMul(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.vf[ft][specialOp & 3u]));
            return;
        case 0x1C: // MULAq
            emitMul(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.q));
            return;
        case 0x1D: // ABS
            applyDestVec(vtDest, _mm_and_ps(loadNormalizedVf4Vec(m_state.vf[fs]), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))), dest);
            return;
        case 0x1E: // MULAi
            emitMul(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.i));
            return;
        case 0x1F: // CLIP
        {
            const uint32_t wBits = std::bit_cast<uint32_t>(m_state.vf[ft][3]);
            const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
            const __m128i fsVec = _mm_loadu_si128(reinterpret_cast<const __m128i *>(m_state.vf[fs]));
            const __m128i limitVec = _mm_set1_epi32(limit);
            const uint32_t gtPos = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(fsVec, limitVec))));
            const uint32_t gtNeg = static_cast<uint32_t>(_mm_movemask_ps(_mm_castsi128_ps(
                _mm_cmpgt_epi32(_mm_xor_si128(fsVec, _mm_set1_epi32(static_cast<int>(0x80000000u))), limitVec))));
            const uint32_t flags = (gtPos & 1u) |
                                   ((gtNeg & 1u) << 1u) |
                                   ((gtPos & 2u) << 1u) |
                                   ((gtNeg & 2u) << 2u) |
                                   ((gtPos & 4u) << 2u) |
                                   ((gtNeg & 4u) << 3u);
            queueClip(flags);
            return;
        }
        case 0x20: // ADDAq
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.q), false);
            return;
        case 0x21: // MADDAq
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.q), false);
            return;
        case 0x22: // ADDAi
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.i), false);
            return;
        case 0x23: // MADDAi
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.i), false);
            return;
        case 0x24: // SUBAq
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.q), true);
            return;
        case 0x25: // MSUBAq
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.q), true);
            return;
        case 0x26: // SUBAi
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.i), true);
            return;
        case 0x27: // MSUBAi
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), vuBroadcastNormalized(&m_state.i), true);
            return;
        case 0x28: // ADDA
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), loadNormalizedVf4Vec(m_state.vf[ft]), false);
            return;
        case 0x29: // MADDA
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), loadNormalizedVf4Vec(m_state.vf[ft]), false);
            return;
        case 0x2A: // MULA
            emitMul(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), loadNormalizedVf4Vec(m_state.vf[ft]));
            return;
        case 0x2C: // SUBA
            emitAddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), loadNormalizedVf4Vec(m_state.vf[ft]), true);
            return;
        case 0x2D: // MSUBA
            emitMaddSub(accTarget, loadNormalizedVf4Vec(m_state.vf[fs]), loadNormalizedVf4Vec(m_state.vf[ft]), true);
            return;
        case 0x2E: // OPMULA
        {
            alignas(16) float vs[4];
            alignas(16) float vt[4];
            alignas(16) float result[4];
            _mm_store_ps(vs, loadNormalizedVf4Vec(m_state.vf[fs]));
            _mm_store_ps(vt, loadNormalizedVf4Vec(m_state.vf[ft]));
            result[0] = vs[1] * vt[2];
            result[1] = vs[2] * vt[0];
            result[2] = vs[0] * vt[1];
            result[3] = 0.0f;
            applyFmacDestAccTo(accTarget, result, dest);
            return;
        }
        case 0x2F:
        case 0x30: // NOP
            return;
        default:
            reportReservedInstruction(true, instr);
            return;
        }
    }
#else
    float vs[4];
    float vt[4];
    float prod[4];
    float result[4];

    if (op <= 0x2Fu)
    {
        loadNormalizedVf4(m_state.vf[fs], vs);
        switch (op)
        {
        case 0x00: case 0x01: case 0x02: case 0x03:
        {
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + bc;
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x04: case 0x05: case 0x06: case 0x07:
        {
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - bc;
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x08: case 0x09: case 0x0A: case 0x0B:
        {
            float acc[4];
            loadNormalizedVf4(m_state.acc, acc);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * bc;
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        {
            float acc[4];
            loadNormalizedVf4(m_state.acc, acc);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * bc;
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x10: case 0x11: case 0x12: case 0x13:
        {
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            for (int c = 0; c < 4; ++c)
                result[c] = (vs[c] > bc) ? vs[c] : bc;
            applyDest(vd, result, dest);
            return;
        }
        case 0x14: case 0x15: case 0x16: case 0x17:
        {
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            for (int c = 0; c < 4; ++c)
                result[c] = (vs[c] < bc) ? vs[c] : bc;
            applyDest(vd, result, dest);
            return;
        }
        case 0x18: case 0x19: case 0x1A: case 0x1B:
        {
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][op & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * bc;
            applyFmacDestFast(vd, result, dest, FmacFastKind::Mul, nullptr, vs, right);
            return;
        }
        case 0x1C:
        {
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * q;
            applyFmacDestFast(vd, result, dest, FmacFastKind::Mul, nullptr, vs, right);
            return;
        }
        case 0x1D:
        {
            const float i = fastNormalizeVuOperand(m_state.i);
            for (int c = 0; c < 4; ++c)
                result[c] = (vs[c] > i) ? vs[c] : i;
            applyDest(vd, result, dest);
            return;
        }
        case 0x1E:
        {
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * i;
            applyFmacDestFast(vd, result, dest, FmacFastKind::Mul, nullptr, vs, right);
            return;
        }
        case 0x1F:
        {
            const float i = fastNormalizeVuOperand(m_state.i);
            for (int c = 0; c < 4; ++c)
                result[c] = (vs[c] < i) ? vs[c] : i;
            applyDest(vd, result, dest);
            return;
        }
        case 0x20:
        {
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + q;
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x21:
        {
            float acc[4];
            loadNormalizedVf4(m_state.acc, acc);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * q;
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x22:
        {
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + i;
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x23:
        {
            float acc[4];
            loadNormalizedVf4(m_state.acc, acc);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * i;
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x24:
        {
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - q;
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x25:
        {
            float acc[4];
            loadNormalizedVf4(m_state.acc, acc);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * q;
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x26:
        {
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - i;
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x27:
        {
            float acc[4];
            loadNormalizedVf4(m_state.acc, acc);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * i;
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x28:
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + vt[c];
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, vt);
            return;
        case 0x29:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[ft], vt);
            loadNormalizedVf4(m_state.acc, acc);
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * vt[c];
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, vt);
            return;
        }
        case 0x2A:
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * vt[c];
            applyFmacDestFast(vd, result, dest, FmacFastKind::Mul, nullptr, vs, vt);
            return;
        case 0x2B:
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = (vs[c] > vt[c]) ? vs[c] : vt[c];
            applyDest(vd, result, dest);
            return;
        case 0x2C:
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - vt[c];
            applyFmacDestFast(vd, result, dest, FmacFastKind::AddSub, nullptr, vs, vt);
            return;
        case 0x2D:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[ft], vt);
            loadNormalizedVf4(m_state.acc, acc);
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * vt[c];
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestFast(vd, result, dest, FmacFastKind::MaddSub, prod, vs, vt);
            return;
        }
        case 0x2E:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[ft], vt);
            loadNormalizedVf4(m_state.acc, acc);
            result[0] = acc[0] - vs[1] * vt[2];
            result[1] = acc[1] - vs[2] * vt[0];
            result[2] = acc[2] - vs[0] * vt[1];
            result[3] = 0.0f;
            applyFmacDest(vd, result, dest);
            return;
        }
        case 0x2F:
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = (vs[c] < vt[c]) ? vs[c] : vt[c];
            applyDest(vd, result, dest);
            return;
        }
    }

    if (op >= 0x3Cu)
    {
        const uint8_t specialOp = static_cast<uint8_t>((instr & 0x3u) | ((instr >> 4) & 0x7Cu));
        float *vtDest = vfDstOverride ? vfDstOverride : m_state.vf[ft];

        switch (specialOp)
        {
        case 0x00: case 0x01: case 0x02: case 0x03:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][specialOp & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + bc;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x04: case 0x05: case 0x06: case 0x07:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][specialOp & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - bc;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x08: case 0x09: case 0x0A: case 0x0B:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.acc, acc);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][specialOp & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * bc;
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x0C: case 0x0D: case 0x0E: case 0x0F:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.acc, acc);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][specialOp & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * bc;
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x10:
            for (int c = 0; c < 4; ++c)
            {
                int32_t iv;
                std::memcpy(&iv, &m_state.vf[fs][c], 4);
                result[c] = static_cast<float>(iv);
            }
            applyDest(vtDest, result, dest);
            return;
        case 0x11:
            for (int c = 0; c < 4; ++c)
            {
                int32_t iv;
                std::memcpy(&iv, &m_state.vf[fs][c], 4);
                result[c] = static_cast<float>(iv) * (1.0f / 16.0f);
            }
            applyDest(vtDest, result, dest);
            return;
        case 0x12:
            for (int c = 0; c < 4; ++c)
            {
                int32_t iv;
                std::memcpy(&iv, &m_state.vf[fs][c], 4);
                result[c] = static_cast<float>(iv) * (1.0f / 4096.0f);
            }
            applyDest(vtDest, result, dest);
            return;
        case 0x13:
            for (int c = 0; c < 4; ++c)
            {
                int32_t iv;
                std::memcpy(&iv, &m_state.vf[fs][c], 4);
                result[c] = static_cast<float>(iv) * (1.0f / 32768.0f);
            }
            applyDest(vtDest, result, dest);
            return;
        case 0x14:
            loadNormalizedVf4(m_state.vf[fs], vs);
            for (int c = 0; c < 4; ++c)
                result[c] = std::bit_cast<float>(vuFloatToInt(vs[c], 1.0f));
            applyDest(vtDest, result, dest);
            return;
        case 0x15:
            loadNormalizedVf4(m_state.vf[fs], vs);
            for (int c = 0; c < 4; ++c)
                result[c] = std::bit_cast<float>(vuFloatToInt(vs[c], 16.0f));
            applyDest(vtDest, result, dest);
            return;
        case 0x16:
            loadNormalizedVf4(m_state.vf[fs], vs);
            for (int c = 0; c < 4; ++c)
                result[c] = std::bit_cast<float>(vuFloatToInt(vs[c], 4096.0f));
            applyDest(vtDest, result, dest);
            return;
        case 0x17:
            loadNormalizedVf4(m_state.vf[fs], vs);
            for (int c = 0; c < 4; ++c)
                result[c] = std::bit_cast<float>(vuFloatToInt(vs[c], 32768.0f));
            applyDest(vtDest, result, dest);
            return;
        case 0x18: case 0x19: case 0x1A: case 0x1B:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float bc = fastNormalizeVuOperand(m_state.vf[ft][specialOp & 3u]);
            const float right[4] = {bc, bc, bc, bc};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * bc;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::Mul, nullptr, vs, right);
            return;
        }
        case 0x1C:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * q;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::Mul, nullptr, vs, right);
            return;
        }
        case 0x1D:
            loadNormalizedVf4(m_state.vf[fs], vs);
            for (int c = 0; c < 4; ++c)
                result[c] = std::fabs(vs[c]);
            applyDest(vtDest, result, dest);
            return;
        case 0x1E:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * i;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::Mul, nullptr, vs, right);
            return;
        }
        case 0x1F:
        {
            const uint32_t wBits = std::bit_cast<uint32_t>(m_state.vf[ft][3]);
            const int32_t limit = (wBits & 0x7F800000u) != 0u ? static_cast<int32_t>(wBits & 0x7FFFFFFFu) : 0x007FFFFF;
            auto exceedsClipPlane = [limit](float value, uint32_t signMask) -> bool
            {
                const int32_t orderedBits = static_cast<int32_t>(std::bit_cast<uint32_t>(value) ^ signMask);
                return orderedBits > limit;
            };
            uint32_t flags = 0u;
            if (exceedsClipPlane(m_state.vf[fs][0], 0x00000000u)) flags |= 0x01u;
            if (exceedsClipPlane(m_state.vf[fs][0], 0x80000000u)) flags |= 0x02u;
            if (exceedsClipPlane(m_state.vf[fs][1], 0x00000000u)) flags |= 0x04u;
            if (exceedsClipPlane(m_state.vf[fs][1], 0x80000000u)) flags |= 0x08u;
            if (exceedsClipPlane(m_state.vf[fs][2], 0x00000000u)) flags |= 0x10u;
            if (exceedsClipPlane(m_state.vf[fs][2], 0x80000000u)) flags |= 0x20u;
            queueClip(flags);
            return;
        }
        case 0x20:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + q;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x21:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.acc, acc);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * q;
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x22:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + i;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x23:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.acc, acc);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * i;
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x24:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - q;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x25:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.acc, acc);
            const float q = fastNormalizeVuOperand(m_state.q);
            const float right[4] = {q, q, q, q};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * q;
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x26:
        {
            loadNormalizedVf4(m_state.vf[fs], vs);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - i;
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, right);
            return;
        }
        case 0x27:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.acc, acc);
            const float i = fastNormalizeVuOperand(m_state.i);
            const float right[4] = {i, i, i, i};
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * i;
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, right);
            return;
        }
        case 0x28:
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] + vt[c];
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, vt);
            return;
        case 0x29:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.vf[ft], vt);
            loadNormalizedVf4(m_state.acc, acc);
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * vt[c];
                result[c] = acc[c] + prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, vt);
            return;
        }
        case 0x2A:
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] * vt[c];
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::Mul, nullptr, vs, vt);
            return;
        case 0x2C:
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.vf[ft], vt);
            for (int c = 0; c < 4; ++c)
                result[c] = vs[c] - vt[c];
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::AddSub, nullptr, vs, vt);
            return;
        case 0x2D:
        {
            float acc[4];
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.vf[ft], vt);
            loadNormalizedVf4(m_state.acc, acc);
            for (int c = 0; c < 4; ++c)
            {
                prod[c] = vs[c] * vt[c];
                result[c] = acc[c] - prod[c];
            }
            applyFmacDestAccFastTo(accTarget, result, dest, FmacFastKind::MaddSub, prod, vs, vt);
            return;
        }
        case 0x2E:
            loadNormalizedVf4(m_state.vf[fs], vs);
            loadNormalizedVf4(m_state.vf[ft], vt);
            result[0] = vs[1] * vt[2];
            result[1] = vs[2] * vt[0];
            result[2] = vs[0] * vt[1];
            result[3] = 0.0f;
            applyFmacDestAccTo(accTarget, result, dest);
            return;
        case 0x2F:
        case 0x30:
            return;
        default:
            reportReservedInstruction(true, instr);
            return;
        }
    }
#endif

    reportReservedInstruction(true, instr);
}
