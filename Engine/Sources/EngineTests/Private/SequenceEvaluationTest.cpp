#include <ZnEngine/Assets/ResSequence.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<SequenceProduct>
#include <ZnEngine/Sequence/SequenceEvaluation.h>
#include <ZnAsset/ProductBlob.h>

#include <gtest/gtest.h>
#include <cmath>
#include <initializer_list>
#include <vector>

// シーケンスの純関数評価(CutsceneModel.md §3 手順 3): ResSequence のロード検証、EvaluateSequence(共有カーブ評価器・
// カメラカット・可視・AnimClip 駆動)、イベントの掃引規則(順/逆・大 dt・ループ展開・seek 非発火・端の包含)、
// 再生状態の進め方と seek 決定性。product は ProductBlobBuilder で手組みする(C# cooker と同じ ZPRB 形)。
namespace
{
	using namespace zen;

	SequenceProductKey Key(int64_t tick, float value, uint8_t interp = 1)
	{
		SequenceProductKey k{};
		k.tick = tick;
		k.value = value;
		k.interp = interp;
		return k;
	}

	/** 手組み product の材料(C# SequenceCooker が作るのと同じ平坦な形)。 */
	struct Builder final
	{
		uint32_t rateNumerator{ 30 };
		int64_t duration{ 120 };
		uint32_t bindingCount{ 2 };
		std::vector<SequenceProductCurve> curves{};
		std::vector<SequenceProductKey> keys{};
		std::vector<SequenceProductTransformTrack> transforms{};
		std::vector<SequenceProductPropertyTrack> properties{};
		std::vector<SequenceProductCameraCut> cuts{};
		std::vector<SequenceProductAnimClipSection> anims{};
		std::vector<SequenceProductEvent> events{};
		std::vector<SequenceProductVisibilitySection> visibility{};

		/** カーブ 1 本を足す(戻り = カーブ番号)。 */
		uint32_t Curve(std::initializer_list<SequenceProductKey> k, uint8_t pre = 0, uint8_t post = 0)
		{
			SequenceProductCurve c{};
			c.keyStart = static_cast<uint32_t>(keys.size());
			c.keyCount = static_cast<uint32_t>(k.size());
			c.preExtrapolation = pre;
			c.postExtrapolation = post;
			keys.insert(keys.end(), k.begin(), k.end());
			curves.push_back(c);
			return static_cast<uint32_t>(curves.size() - 1);
		}

		template<class T>
		static ProductSpan<T> Append(ProductBlobBuilder<SequenceProduct>& b, const std::vector<T>& items)
		{
			return b.Append(Span<const T>{ items.data(), items.size() });
		}

		[[nodiscard]] ProductStorage Build() const
		{
			std::vector<SequenceProductBinding> bindings(bindingCount);
			ProductBlobBuilder<SequenceProduct> b{};
			b.Root().rateNumerator = rateNumerator;
			b.Root().rateDenominator = 1;
			b.Root().duration = duration;
			b.Root().bindings = Append(b, bindings);
			b.Root().cameraCuts = Append(b, cuts);
			b.Root().transformTracks = Append(b, transforms);
			b.Root().propertyTracks = Append(b, properties);
			b.Root().animClipSections = Append(b, anims);
			b.Root().events = Append(b, events);
			b.Root().visibilitySections = Append(b, visibility);
			b.Root().curves = Append(b, curves);
			b.Root().keys = Append(b, keys);
			const std::vector<std::byte> bytes{ b.Finish() };
			return ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
		}
	};

	SequenceProductEvent Event(int64_t tick, uint32_t hash, uint16_t slot = ResSequence::kNoSlot)
	{
		SequenceProductEvent e{};
		e.tick = tick;
		e.nameHash = hash;
		e.slot = slot;
		return e;
	}

	std::vector<uint32_t> Hashes(const std::vector<SequenceEventRecord>& records)
	{
		std::vector<uint32_t> out{};
		for (const SequenceEventRecord& r : records) { out.push_back(r.nameHash); }
		return out;
	}
}

TEST(SequenceEvaluationTest, TransformAndPropertyTracksUseSharedCurves)
{
	Builder b{};
	SequenceProductTransformTrack transform{};
	transform.slot = 1;
	transform.curveStart = b.Curve({ Key(0, 0.0f), Key(30, 3.0f) }); // 位置 x: 1 秒で 0 → 3
	b.Curve({ Key(0, 5.0f) });                                         // y
	b.Curve({});                                                        // z(キー無し = 0)
	b.Curve({ Key(0, 0.0f) });                                         // 回転 x
	b.Curve({ Key(0, 90.0f) });                                        // 回転 y(度)
	b.Curve({ Key(0, 0.0f) });                                         // 回転 z
	for (int i = 0; i < 3; ++i) { b.Curve({ Key(0, 1.0f) }); }        // スケール
	b.transforms.push_back(transform);

	SequenceProductPropertyTrack color{};
	color.slot = 0;
	color.valueKind = 4;
	color.curveCount = 4;
	color.curveStart = b.Curve({ Key(0, 0.0f), Key(30, 1.0f) });
	b.Curve({ Key(0, 0.5f) });
	b.Curve({ Key(0, 0.25f) });
	b.Curve({ Key(0, 1.0f) });
	color.componentTypeId = 0x1234;
	color.fieldId = 0x5678;
	b.properties.push_back(color);

	SequenceProductPropertyTrack toggle{};
	toggle.slot = 0;
	toggle.valueKind = 2; // Bool(ステップ)
	toggle.curveCount = 1;
	toggle.curveStart = b.Curve({ Key(0, 0.0f, 0), Key(20, 1.0f, 0) });
	b.properties.push_back(toggle);

	ResSequence seq{};
	ASSERT_TRUE(seq.LoadFromBlob(b.Build()));
	SequenceEvalOutput out{};
	EvaluateSequence(seq, 15.0, out);

	ASSERT_EQ(out.transforms.size(), 1u);
	const SequenceTransformWrite& t{ out.transforms[0] };
	EXPECT_EQ(t.slot, 1);
	EXPECT_FLOAT_EQ(t.position.GetX(), 1.5f);
	EXPECT_FLOAT_EQ(t.position.GetY(), 5.0f);
	EXPECT_FLOAT_EQ(t.position.GetZ(), 0.0f);
	EXPECT_FLOAT_EQ(t.rotationDegrees.GetY(), 90.0f);
	const Quaternion expected{ Quaternion::FromEulerZXYEx(0.0f, 90.0f * 3.14159265358979323846f / 180.0f, 0.0f) };
	EXPECT_NEAR(t.rotation.GetY(), expected.GetY(), 1e-6);
	EXPECT_NEAR(t.rotation.GetW(), expected.GetW(), 1e-6);
	EXPECT_FLOAT_EQ(t.scale.GetX(), 1.0f);

	ASSERT_EQ(out.fields.size(), 2u);
	EXPECT_EQ(out.fields[0].componentTypeId, 0x1234u);
	EXPECT_EQ(out.fields[0].channelCount, 4);
	EXPECT_FLOAT_EQ(out.fields[0].values[0], 0.5f);
	EXPECT_FLOAT_EQ(out.fields[0].values[3], 1.0f);
	EXPECT_FLOAT_EQ(out.fields[1].values[0], 0.0f); // 20 tick まではステップで 0
	EvaluateSequence(seq, 25.0, out);
	EXPECT_FLOAT_EQ(out.fields[1].values[0], 1.0f);
}

TEST(SequenceEvaluationTest, CameraVisibilityAndAnimSections)
{
	Builder b{};
	b.bindingCount = 3;
	SequenceProductCameraCut cut0{};
	cut0.start = 0;
	cut0.end = 60;
	cut0.slot = 2;
	SequenceProductCameraCut cut1{};
	cut1.start = 60;
	cut1.end = 90;
	cut1.slot = 1;
	b.cuts = { cut0, cut1 };
	SequenceProductVisibilitySection vis{};
	vis.start = 10;
	vis.end = 20;
	vis.slot = 0;
	SequenceProductVisibilitySection vis2{ vis };
	vis2.start = 40;
	vis2.end = 50;
	b.visibility = { vis, vis2 };
	SequenceProductAnimClipSection anim{};
	anim.start = 30;
	anim.end = 90;
	anim.clip = Guid{ 7, 8 };
	anim.clipStartTick = 15;
	anim.rate = 2.0f;
	anim.slot = 1;
	anim.loop = 1;
	b.anims = { anim };

	ResSequence seq{};
	ASSERT_TRUE(seq.LoadFromBlob(b.Build()));
	SequenceEvalOutput out{};

	EvaluateSequence(seq, 59.999, out);
	EXPECT_EQ(out.cameraSlot, 2);
	EvaluateSequence(seq, 60.0, out); // 区間は [start, end)
	EXPECT_EQ(out.cameraSlot, 1);
	EvaluateSequence(seq, 90.0, out);
	EXPECT_EQ(out.cameraSlot, ResSequence::kNoSlot);

	EvaluateSequence(seq, 45.0, out);
	ASSERT_EQ(out.visibility.size(), 1u);
	EXPECT_TRUE(out.visibility[0].visible);
	ASSERT_EQ(out.animations.size(), 1u);
	EXPECT_EQ(out.animations[0].clip, (Guid{ 7, 8 }));
	EXPECT_FLOAT_EQ(out.animations[0].clipSeconds, (15.0f + 15.0f * 2.0f) / 30.0f); // (15 + (45-30)×2) tick = 1.5 秒
	EXPECT_TRUE(out.animations[0].loop);

	EvaluateSequence(seq, 25.0, out);
	EXPECT_FALSE(out.visibility[0].visible);
	EXPECT_TRUE(out.animations.empty());
}

TEST(SequenceEvaluationTest, EventsForwardBackwardLargeDtAndInclusiveEnd)
{
	const std::vector<SequenceProductEvent> events{ Event(10, 1), Event(20, 2), Event(20, 3), Event(50, 4) };
	const Span<const SequenceProductEvent> span{ events.data(), events.size() };
	std::vector<SequenceEventRecord> out{};

	CollectSequenceEvents(span, 0.0, 15.0, 0, 60, false, false, out);
	EXPECT_EQ(Hashes(out), (std::vector<uint32_t>{ 1 }));
	out.clear();
	CollectSequenceEvents(span, 15.0, 20.0, 0, 60, false, false, out); // [prev, cur): 20 ちょうどは次のフレーム
	EXPECT_TRUE(out.empty());
	CollectSequenceEvents(span, 20.0, 60.0, 0, 60, false, false, out); // 大きな dt = 全部・時系列順
	EXPECT_EQ(Hashes(out), (std::vector<uint32_t>{ 2, 3, 4 }));
	out.clear();
	CollectSequenceEvents(span, 55.0, 20.0, 0, 60, false, false, out); // 逆再生 (cur, prev] は降順
	EXPECT_EQ(Hashes(out), (std::vector<uint32_t>{ 4 }));
	out.clear();
	CollectSequenceEvents(span, 45.0, 50.0, 0, 60, false, true, out);  // 端に到達したフレームは端ちょうどを含める
	EXPECT_EQ(Hashes(out), (std::vector<uint32_t>{ 4 }));
	out.clear();
	CollectSequenceEvents(span, 30.0, 30.0, 0, 60, false, false, out); // 区間なし(seek 直後)
	EXPECT_TRUE(out.empty());
}

TEST(SequenceEvaluationTest, EventsLoopUnwrapsLaps)
{
	const std::vector<SequenceProductEvent> events{ Event(10, 1), Event(50, 2), Event(70, 9) }; // 70 は範囲外
	const Span<const SequenceProductEvent> span{ events.data(), events.size() };
	std::vector<SequenceEventRecord> out{};
	// 範囲 [0, 60)。55 → 125(= 2 周目の 5)まで: 1 周目の残りは無し → 2 周目 10, 50 → 3 周目の手前まで。
	CollectSequenceEvents(span, 55.0, 125.0, 0, 60, true, false, out);
	EXPECT_EQ(Hashes(out), (std::vector<uint32_t>{ 1, 2 }));
	out.clear();
	// 逆方向のループ: 5 → -15(前の周の 45)まで = 前の周の 50 を通る。
	CollectSequenceEvents(span, 5.0, -15.0, 0, 60, true, false, out);
	EXPECT_EQ(Hashes(out), (std::vector<uint32_t>{ 2 }));
}

TEST(SequenceEvaluationTest, PlaybackAdvanceLoopClampAndSeek)
{
	const curves::Rate rate{ .numerator = 30, .denominator = 1 };
	SequencePlaybackState state{};
	state.rangeStart = 0;
	state.rangeEnd = 60;

	SequenceStep step{ state.Advance(0.5, rate) }; // 15 tick
	EXPECT_DOUBLE_EQ(step.prevTick, 0.0);
	EXPECT_DOUBLE_EQ(step.currentTick, 15.0);
	EXPECT_FALSE(step.reachedEnd);

	step = state.Advance(5.0, rate); // 非ループ: 端でクランプして停止
	EXPECT_DOUBLE_EQ(step.currentTick, 60.0);
	EXPECT_TRUE(step.reachedEnd);
	EXPECT_FALSE(state.playing);
	step = state.Advance(1.0, rate); // 停止中は掃引なし
	EXPECT_DOUBLE_EQ(step.prevTick, step.currentTick);

	state.playing = true;
	state.loop = true;
	state.Seek(50.0);
	step = state.Advance(1.0, rate); // 50 → 80(連続値)、状態は 20 へ折り返す
	EXPECT_DOUBLE_EQ(step.prevTick, 50.0);
	EXPECT_DOUBLE_EQ(step.currentTick, 80.0);
	EXPECT_DOUBLE_EQ(state.tick, 20.0);

	state.playRate = -1.0; // 逆再生
	step = state.Advance(1.0, rate);
	EXPECT_DOUBLE_EQ(step.currentTick, -10.0);
	EXPECT_DOUBLE_EQ(state.tick, 50.0);

	state.Seek(1000.0); // 範囲へクランプ
	EXPECT_DOUBLE_EQ(state.tick, 60.0);
}

TEST(SequenceEvaluationTest, SeekIsDeterministic)
{
	Builder b{};
	SequenceProductPropertyTrack track{};
	track.valueKind = 0;
	track.curveCount = 1;
	track.curveStart = b.Curve({ Key(0, 0.0f, 2), Key(40, 3.0f, 2), Key(90, -1.0f, 2) }, 0, 4);
	b.properties.push_back(track);
	ResSequence seq{};
	ASSERT_TRUE(seq.LoadFromBlob(b.Build()));

	SequenceEvalOutput direct{};
	EvaluateSequence(seq, 73.25, direct);
	// 進めながら評価してから同じ時刻へ戻っても同じ値(評価は状態を持たない)。
	SequenceEvalOutput walked{};
	for (double t = 0.0; t < 200.0; t += 7.5) { EvaluateSequence(seq, t, walked); }
	EvaluateSequence(seq, 73.25, walked);
	EXPECT_EQ(direct.fields[0].values[0], walked.fields[0].values[0]);
}

TEST(SequenceEvaluationTest, RejectsMalformedProducts)
{
	{
		Builder b{};
		b.Curve({ Key(10, 0.0f), Key(10, 1.0f) }); // tick が昇順でない
		ResSequence seq{};
		EXPECT_FALSE(seq.LoadFromBlob(b.Build()));
	}
	{
		Builder b{};
		SequenceProductTransformTrack t{};
		t.slot = 0;
		t.curveStart = b.Curve({ Key(0, 0.0f) }); // 9 本に足りない
		b.transforms.push_back(t);
		ResSequence seq{};
		EXPECT_FALSE(seq.LoadFromBlob(b.Build()));
	}
	{
		Builder b{};
		SequenceProductCameraCut a{};
		a.start = 0;
		a.end = 50;
		SequenceProductCameraCut c{ a };
		c.start = 40; // 重なり
		c.end = 70;
		b.cuts = { a, c };
		ResSequence seq{};
		EXPECT_FALSE(seq.LoadFromBlob(b.Build()));
	}
	{
		Builder b{};
		b.bindingCount = 1;
		b.events = { Event(0, 1, 5) }; // slot が範囲外
		ResSequence seq{};
		EXPECT_FALSE(seq.LoadFromBlob(b.Build()));
	}
	{
		Builder b{};
		SequenceProductPropertyTrack p{};
		p.valueKind = 1; // Vector3 = 3 本のはずが 1 本
		p.curveCount = 1;
		p.curveStart = b.Curve({ Key(0, 0.0f) });
		b.properties.push_back(p);
		ResSequence seq{};
		EXPECT_FALSE(seq.LoadFromBlob(b.Build()));
	}
}
