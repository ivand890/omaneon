#include "layout.h"
#include "shape.h"
#include <QJsonDocument>
#include <QtTest>
#include <cmath>
#include <random>
#include <set>

namespace {
QRectF visualRectPx(const Placement &p, bool ring, QSizeF canvas = {320.0, 200.0})
{
    const QRectF norm = ring ? QRectF(p.x, p.y, p.width, p.height) : Layout::polygon(p).boundingRect();
    return {norm.x() * canvas.width(), norm.y() * canvas.height(),
            norm.width() * canvas.width(), norm.height() * canvas.height()};
}

double rectGapPx(const QRectF &a, const QRectF &b)
{
    const double dx = qMax(0.0, qMax(b.left() - a.right(), a.left() - b.right()));
    const double dy = qMax(0.0, qMax(b.top() - a.bottom(), a.top() - b.bottom()));
    if (dx == 0.0 && dy == 0.0) {
        return -1.0;
    }
    return qMax(dx, dy);
}

bool validPlacement(const Layout::Target &target, const Placement &p)
{
    Placement validated;
    return Layout::placementFromJson(Layout::json(p), &validated, nullptr, !target.zone.isEmpty());
}
}

class ArrangeTests : public QObject
{
    Q_OBJECT

private slots:
    void pureOverlappingAndScattered()
    {
        using T = Layout::Target;
        const T a{"a", {}}, b{"b", {}}, c{"c", {}}, d{"d", {}};

        // Empty participants returns unchanged.
        Layout::Items one{{a, {0.1, 0.1, 0.2, 0.2, 0}}};
        QCOMPARE(Layout::arrange(one, {}, {}), one);

        // Single off-center item moves to center; arranging again is a no-op.
        const auto centered = Layout::arrange(one, {}, {a});
        QVERIFY(!(centered == one));
        QVERIFY(std::abs(centered[a].x + centered[a].width / 2.0 - 0.5) < 1e-9);
        QVERIFY(std::abs(centered[a].y + centered[a].height / 2.0 - 0.5) < 1e-9);
        QCOMPARE(Layout::arrange(centered, {}, {a}), centered);

        // Four overlapping identical items arrange cleanly into 2x2 balanced rows with equal pixel gaps.
        Layout::Items stacked{
            {a, {0.2, 0.2, 0.3, 0.25, 0}},
            {b, {0.2, 0.2, 0.3, 0.25, 0}},
            {c, {0.2, 0.2, 0.3, 0.25, 0}},
            {d, {0.2, 0.2, 0.3, 0.25, 0}}
        };
        const auto arranged = Layout::arrange(stacked, {}, {a, b, c, d});
        QCOMPARE(Layout::arrange(arranged, {}, {a, b, c, d}), arranged);
        // Deterministic tie-break: a, b on top row; c, d on bottom row.
        const auto ra = visualRectPx(arranged[a], false);
        const auto rb = visualRectPx(arranged[b], false);
        const auto rc = visualRectPx(arranged[c], false);
        const auto rd = visualRectPx(arranged[d], false);
        QVERIFY(std::abs(ra.center().y() - rb.center().y()) < 1e-6);
        QVERIFY(std::abs(rc.center().y() - rd.center().y()) < 1e-6);
        QVERIFY(ra.right() < rb.left());
        QVERIFY(rc.right() < rd.left());
        QVERIFY(ra.bottom() < rc.top());
        // Horizontal and vertical gaps are equal in canvas pixels.
        const double gapX = rb.left() - ra.right();
        const double gapY = rc.top() - ra.bottom();
        QVERIFY(gapX >= 9.9);
        QVERIFY(std::abs(gapX - gapY) < 1e-6);
        // Sizes stay unchanged.
        for (const auto &t : {a, b, c, d}) {
            QCOMPARE(arranged[t].width, stacked[t].width);
            QCOMPARE(arranged[t].height, stacked[t].height);
            QCOMPARE(arranged[t].rotation, 0.0);
        }

        // Reading order: what is above stays above, what is on the left stays on the left.
        Layout::Items scattered{
            {a, {0.75, 0.72, 0.25, 0.2, 0}}, // bottom-right
            {b, {0.05, 0.08, 0.25, 0.2, 0}}, // top-left
            {c, {0.65, 0.12, 0.25, 0.2, 0}}, // top-right
            {d, {0.08, 0.68, 0.25, 0.2, 0}}  // bottom-left
        };
        const auto ordered = Layout::arrange(scattered, {}, {a, b, c, d});
        QCOMPARE(Layout::arrange(ordered, {}, {a, b, c, d}), ordered);
        QVERIFY(ordered[b].x < ordered[c].x);
        QVERIFY(ordered[d].x < ordered[a].x);
        QVERIFY(ordered[b].y < ordered[d].y);
        QVERIFY(ordered[c].y < ordered[a].y);
    }

    void pureRotatedAndRings()
    {
        using T = Layout::Target;
        const T r1{"rot1", {}}, r2{"rot2", {}}, ring{"ring", {}}, flat{"flat", {}};
        const Placement ringStart = Shape::roundPlacement({0.3, 0.3, 0.2, 0.2, 45.0}, false);
        Layout::Items items{
            {r1, {0.25, 0.25, 0.35, 0.12, 37.5}},
            {r2, {0.28, 0.28, 0.35, 0.12, 142.0}},
            {ring, ringStart},
            {flat, {0.26, 0.27, 0.25, 0.15, 90.0}}
        };
        const auto isRing = [&](const T &t) { return t == ring; };
        const auto arranged = Layout::arrange(items, {}, {r1, r2, ring, flat}, {}, isRing);
        QCOMPARE(Layout::arrange(arranged, {}, {r1, r2, ring, flat}, {}, isRing), arranged);

        // Rotations never change, rings stay round, and rotated polygons do not overlap.
        for (const auto &t : {r1, r2, ring, flat}) {
            QCOMPARE(arranged[t].rotation, items[t].rotation);
            QVERIFY(validPlacement(t, arranged[t]));
            const auto box = visualRectPx(arranged[t], isRing(t));
            QVERIFY(box.left() >= -1e-6 && box.right() <= 320.0 + 1e-6);
            QVERIFY(box.top() >= -1e-6 && box.bottom() <= 200.0 + 1e-6);
        }
        QVERIFY(std::abs(arranged[ring].width * 320.0 - arranged[ring].height * 200.0) < 1e-9);
        const QList<T> list{r1, r2, ring, flat};
        for (int i = 0; i < list.size(); ++i) {
            for (int j = i + 1; j < list.size(); ++j) {
                const auto bi = visualRectPx(arranged[list[i]], isRing(list[i]));
                const auto bj = visualRectPx(arranged[list[j]], isRing(list[j]));
                QVERIFY2(rectGapPx(bi, bj) >= 9.9, "Expected visible gap between arranged boxes");
                Placement pi = arranged[list[i]];
                Placement pj = arranged[list[j]];
                if (isRing(list[i])) pi.rotation = 0;
                if (isRing(list[j])) pj.rotation = 0;
                QVERIFY(!Layout::overlaps(pi, pj));
            }
        }

        // Shrinking a layout with a ring keeps the ring round and leaves its rotation untouched.
        Layout::Items big{
            {r1, {0.1, 0.1, 0.8, 0.5, 25.0}},
            {ring, Shape::roundPlacement({0.2, 0.2, 0.6, 0.6, 133.0}, false)},
            {flat, {0.1, 0.1, 0.8, 0.5, 0.0}}
        };
        const auto shrunk = Layout::arrange(big, {}, {r1, ring, flat}, {}, isRing);
        QVERIFY(shrunk[ring].width < big[ring].width);
        QCOMPARE(shrunk[ring].rotation, 133.0);
        QVERIFY(std::abs(shrunk[ring].width * 320.0 - shrunk[ring].height * 200.0) < 1e-9);
        QCOMPARE(Layout::arrange(shrunk, {}, {r1, ring, flat}, {}, isRing), shrunk);
    }

    void pureGroupsAndInactiveMembers()
    {
        using T = Layout::Target;
        const T g1{"d0", {}}, g2{"d1", {}}, gEmpty{"ctrl", "empty"}, solo{"d2", {}}, hidden{"d3", {}};
        const T offA{"off0", {}}, offB{"off1", {}};
        Layout::Items items{
            {g1, {0.1, 0.1, 0.18, 0.14, 15.0}},
            {g2, {0.32, 0.2, 0.14, 0.18, 300.0}},
            {gEmpty, {0.22, 0.16, 0.1, 0.1, 0.0}},
            {solo, {0.15, 0.15, 0.2, 0.2, 0.0}},
            {hidden, {0.8, 0.8, 0.1, 0.1, 0.0}},
            {offA, {0.02, 0.02, 0.1, 0.1, 0.0}},
            {offB, {0.05, 0.05, 0.1, 0.1, 0.0}}
        };
        Layout::Groups groups{
            {"00000000000000000000000000000001", {"Group 1", {g1, g2, gEmpty}}},
            {"00000000000000000000000000000002", {"Hidden Group", {offA, offB}}}
        };
        // Only g1, g2 and solo participate; gEmpty moves with Group 1, while hidden and Hidden Group stay put.
        const QList<T> participants{g1, g2, solo};
        const auto arranged = Layout::arrange(items, groups, participants);
        QCOMPARE(Layout::arrange(arranged, groups, participants), arranged);

        // Relative offsets inside Group 1 are preserved exactly, including the inactive member.
        const QPointF d12Before(items[g2].x - items[g1].x, items[g2].y - items[g1].y);
        const QPointF d12After(arranged[g2].x - arranged[g1].x, arranged[g2].y - arranged[g1].y);
        QVERIFY(std::abs(d12After.x() - d12Before.x()) < 1e-12);
        QVERIFY(std::abs(d12After.y() - d12Before.y()) < 1e-12);
        const QPointF d1eBefore(items[gEmpty].x - items[g1].x, items[gEmpty].y - items[g1].y);
        const QPointF d1eAfter(arranged[gEmpty].x - arranged[g1].x, arranged[gEmpty].y - arranged[g1].y);
        QVERIFY(std::abs(d1eAfter.x() - d1eBefore.x()) < 1e-12);
        QVERIFY(std::abs(d1eAfter.y() - d1eBefore.y()) < 1e-12);
        QCOMPARE(arranged[g1].rotation, 15.0);
        QCOMPARE(arranged[g2].rotation, 300.0);

        // Non-participating solo and non-participating group never move.
        QCOMPARE(arranged[hidden], items[hidden]);
        QCOMPARE(arranged[offA], items[offA]);
        QCOMPARE(arranged[offB], items[offB]);

        // Group's visual box does not overlap solo.
        const QRectF groupBox = visualRectPx(arranged[g1], false) | visualRectPx(arranged[g2], false);
        const QRectF soloBox = visualRectPx(arranged[solo], false);
        QVERIFY(rectGapPx(groupBox, soloBox) >= 9.9);
    }

    void pureSplitZonesStayAdjacent()
    {
        using T = Layout::Target;
        const T z1{"nollie", "ch1"}, z2{"nollie", "ch2"}, z3{"nollie", "ch3"};
        const T other1{"gpu", {}}, other2{"mouse", {}};
        // Scatter nollie's zones with gpu and mouse in between.
        Layout::Items items{
            {z1, {0.05, 0.10, 0.14, 0.12, 0}},
            {other1, {0.35, 0.12, 0.14, 0.12, 0}},
            {z2, {0.60, 0.10, 0.14, 0.12, 0}},
            {other2, {0.20, 0.65, 0.14, 0.12, 0}},
            {z3, {0.75, 0.70, 0.14, 0.12, 0}}
        };
        const QList<T> participants{z1, z2, z3, other1, other2};
        const auto arranged = Layout::arrange(items, {}, participants);
        QCOMPARE(Layout::arrange(arranged, {}, participants), arranged);

        // Sort arranged targets in visual reading order (row y then x) and verify nollie's zones are contiguous.
        QList<T> order = participants;
        std::sort(order.begin(), order.end(), [&](const T &a, const T &b) {
            const auto ra = visualRectPx(arranged[a], false);
            const auto rb = visualRectPx(arranged[b], false);
            if (std::abs(ra.center().y() - rb.center().y()) > 1.0) {
                return ra.center().y() < rb.center().y();
            }
            return ra.center().x() < rb.center().x();
        });
        int first = -1, last = -1;
        for (int i = 0; i < order.size(); ++i) {
            if (order[i].device == "nollie") {
                if (first < 0) first = i;
                last = i;
            }
        }
        QCOMPARE(last - first + 1, 3);
    }

    void pureSelection()
    {
        using T = Layout::Target;
        const T a{"a", {}}, b{"b", {}}, c{"c", {}}, d{"d", {}};
        Layout::Items items{
            {a, {0.10, 0.10, 0.16, 0.14, 0}},
            {b, {0.14, 0.14, 0.16, 0.14, 0}},
            {c, {0.72, 0.72, 0.18, 0.16, 0}},
            {d, {0.74, 0.74, 0.18, 0.16, 0}}
        };
        const QList<T> all{a, b, c, d};

        // 2 selected objects arrange only themselves around their existing center, inside the canvas.
        const QRectF abBefore = visualRectPx(items[a], false) | visualRectPx(items[b], false);
        const auto sel = Layout::arrange(items, {}, all, {a, b});
        QCOMPARE(sel[c], items[c]);
        QCOMPARE(sel[d], items[d]);
        const QRectF ra = visualRectPx(sel[a], false);
        const QRectF rb = visualRectPx(sel[b], false);
        QVERIFY(rectGapPx(ra, rb) >= 9.9);
        const QRectF abAfter = ra | rb;
        QVERIFY(QRectF(0, 0, 320, 200).contains(abAfter));
        QCOMPARE(abAfter.center(), abBefore.center());
        QCOMPARE(Layout::arrange(sel, {}, all, {a, b}), sel);

        auto edge = items;
        edge[a].x = edge[b].x = -.07;
        const auto clamped = Layout::arrange(edge, {}, all, {a, b});
        QCOMPARE(clamped[a].x, 0.);
        QCOMPARE(clamped[c], items[c]);
        QCOMPARE(clamped[d], items[d]);
        QCOMPARE(Layout::arrange(clamped, {}, all, {a, b}), clamped);

        // Selecting 1 whole group (= 1 object) arranges everything instead of treating members separately.
        Layout::Groups groups{{"00000000000000000000000000000001", {"Pair", {a, b}}}};
        const auto whole = Layout::arrange(items, groups, all, {a, b});
        QVERIFY(!(whole[c] == items[c]) || !(whole[d] == items[d]));
        // Relative offset of a and b inside the group stays exact.
        QVERIFY(std::abs((whole[b].x - whole[a].x) - (items[b].x - items[a].x)) < 1e-12);
        QVERIFY(std::abs((whole[b].y - whole[a].y) - (items[b].y - items[a].y)) < 1e-12);
        QCOMPARE(Layout::arrange(whole, groups, all, {a, b}), whole);

        // Selecting 1 group + 1 ungrouped object (= 2 objects) arranges only those 2 objects.
        const auto groupPlusOne = Layout::arrange(items, groups, all, {a, b, c});
        QCOMPARE(groupPlusOne[d], items[d]);
        QVERIFY(std::abs((groupPlusOne[b].x - groupPlusOne[a].x) - (items[b].x - items[a].x)) < 1e-12);
        QCOMPARE(Layout::arrange(groupPlusOne, groups, all, {a, b, c}), groupPlusOne);
    }

    void pureTooManyAndPlacementLimits()
    {
        using T = Layout::Target;
        // 12 oversized devices shrink by one common factor and fit cleanly inside the canvas.
        Layout::Items many;
        QList<T> participants;
        for (int i = 0; i < 12; ++i) {
            T t{QString("dev%1").arg(i, 2, 10, QChar('0')), {}};
            participants.append(t);
            many.insert(t, {0.1 + 0.03 * i, 0.1 + 0.02 * i, 0.45, 0.35, double((i * 17) % 90)});
        }
        const auto arranged = Layout::arrange(many, {}, participants);
        const double factor = arranged[participants[0]].width / many[participants[0]].width;
        QVERIFY(factor > 0.0 && factor < 1.0);
        for (const auto &t : participants) {
            QVERIFY(validPlacement(t, arranged[t]));
            QVERIFY(std::abs(arranged[t].width / many[t].width - factor) < 1e-9);
            QVERIFY(std::abs(arranged[t].height / many[t].height - factor) < 1e-9);
            QCOMPARE(arranged[t].rotation, many[t].rotation);
            const auto box = visualRectPx(arranged[t], false);
            QVERIFY(box.left() >= -1e-6 && box.right() <= 320.0 + 1e-6);
            QVERIFY(box.top() >= -1e-6 && box.bottom() <= 200.0 + 1e-6);
        }
        for (int i = 0; i < participants.size(); ++i) {
            for (int j = i + 1; j < participants.size(); ++j) {
                QVERIFY(rectGapPx(visualRectPx(arranged[participants[i]], false),
                                  visualRectPx(arranged[participants[j]], false)) >= 9.9);
            }
        }
        // Second run must neither move nor shrink again.
        QCOMPARE(Layout::arrange(arranged, {}, participants), arranged);

        // Impossible minimum sizes: a device already at 0.02 blocks shrinking, yet every result stays valid
        // within placement limits and repeating is still a no-op.
        Layout::Items blocked{
            {T{"tiny", {}}, {0.1, 0.1, 0.02, 0.02, 0}},
            {T{"huge1", {}}, {0.2, 0.2, 0.9, 0.9, 0}},
            {T{"huge2", {}}, {0.3, 0.3, 0.9, 0.9, 0}}
        };
        const QList<T> blockedList{T{"tiny", {}}, T{"huge1", {}}, T{"huge2", {}}};
        const auto arrangedBlocked = Layout::arrange(blocked, {}, blockedList);
        for (const auto &t : blockedList) {
            QVERIFY(validPlacement(t, arrangedBlocked[t]));
            QCOMPARE(arrangedBlocked[t].width, blocked[t].width);
            QCOMPARE(arrangedBlocked[t].height, blocked[t].height);
        }
        QCOMPARE(Layout::arrange(arrangedBlocked, {}, blockedList), arrangedBlocked);
    }

    void reflowBeforeShrinking()
    {
        using T = Layout::Target;
        const T a{"a", {}}, b{"b", {}}, c{"c", {}};
        // Three distinct rows exceed the height, but the tall pair fits side by side.
        const Layout::Items items{{a, {0, -.05, .42, .2}}, {b, {0, .08, .42, .6}},
                                  {c, {0, .42, .42, .6}}};
        const auto packed = Layout::arrange(items, {}, items.keys());
        QCOMPARE(packed[b].y, packed[c].y);
        QVERIFY(packed[b].x < packed[c].x);
        for (const auto &t : items.keys()) {
            QCOMPARE(packed[t].width, items[t].width);
            QCOMPARE(packed[t].height, items[t].height);
        }
        QCOMPARE(Layout::arrange(packed, {}, items.keys()), packed);

        // The narrow strip is already at the device minimum. A smaller gap is enough.
        const Layout::Items tight{{a, {0, 0, .02, 1}}, {b, {0, 0, .97, 1}}};
        const auto squeezed = Layout::arrange(tight, {}, tight.keys());
        QCOMPARE(squeezed[a].width, .02);
        QCOMPARE(squeezed[b].width, .97);
        QCOMPARE(rectGapPx(visualRectPx(squeezed[a], false), visualRectPx(squeezed[b], false)), 2.);
        QCOMPARE(Layout::arrange(squeezed, {}, tight.keys()), squeezed);
    }

    void hiddenSelectionLimitsScope()
    {
        const Layout::Target a{"a", {}}, b{"b", {}}, c{"c", {}}, d{"d", {}};
        Layout::Items items{{a, {.1, .1, .2, .2}}, {b, {.2, .2, .2, .2}},
                            {c, {.1, .1, .2, .2}}, {d, {.3, .3, .2, .2}}};
        QCOMPARE(Layout::arrange(items, {}, {a, c}, {a, b}), items);
        QCOMPARE(Layout::arrange(items, {}, {a, c}, {b, d}), items);
        const Layout::Groups groups{{"pair", {"Pair", {b, d}}}};
        QCOMPARE(Layout::arrange(items, groups, {a, c}, {a, b, d}), items);
        QVERIFY(Layout::arrange(items, groups, {a, c}, {b, d}) != items);

        // The single eligible item can still be brought back onto the canvas.
        items[a].x = -.05;
        auto expected = items;
        expected[a].x = 0;
        QCOMPARE(Layout::arrange(items, {}, {a, c}, {a, b}), expected);
    }

    void minimumScaleRoundTrip()
    {
        const Layout::Target a{"a", {}}, b{"b", {}};
        const Layout::Items items{{a, {0, .88, .2, .04}},
                                  {b, {-.16875000000000007, -.75, 1.7375, 2}}};
        const auto once = Layout::arrange(items, {}, items.keys());
        Layout restored;
        const auto bytes = QJsonDocument(QJsonObject{{"a", Layout::json(once[a])},
                                                     {"b", Layout::json(once[b])}}).toJson();
        QVERIFY(Layout::fromJson(QJsonDocument::fromJson(bytes).object(), &restored, nullptr));
        const Layout::Items reload{{a, restored.placements["a"]}, {b, restored.placements["b"]}};
        QCOMPARE(Layout::arrange(reload, {}, reload.keys()), reload);
        QCOMPARE(rectGapPx(visualRectPx(once[a], false), visualRectPx(once[b], false)), 10.);
    }

    void rotatedStripClearance()
    {
        const Layout::Target a{"a", {}}, b{"b", {}};
        const Placement strip{.025, .49, .95, .02, 45};
        Layout::Items items{{a, strip}, {b, strip}};
        const auto once = Layout::arrange(items, {}, items.keys());
        QVERIFY(!Layout::overlaps(once[a], once[b]));
        QCOMPARE(once[a].width, strip.width);
        QCOMPARE(once[b].width, strip.width);
        QCOMPARE(Layout::arrange(once, {}, items.keys()), once);
        items[a].x = -.025;
        items[b].x = .075;
        QCOMPARE(Layout::arrange(items, {}, items.keys()), items);
    }

    void fillRowsWhenOrderCannotFit()
    {
        const Layout::Target a{"a", {}}, b{"b", {}}, c{"c", {}}, d{"d", {}}, e{"e", {}};
        const Layout::Items items{{a, {.1, .27, .54, .46}}, {b, {.2, .27, .54, .46}},
                                  {c, {.4, .27, .37, .46}}, {d, {.5, .27, .37, .46}},
                                  {e, {.8, .49, .02, .02}}};
        const auto once = Layout::arrange(items, {}, items.keys());
        QVERIFY(once[a].y < once[b].y);
        QCOMPARE(once[a].y, once[c].y);
        QCOMPARE(once[b].y, once[d].y);
        QCOMPARE(once[e].y + .01, once[d].y + .23);
        for (const auto &pair : {qMakePair(a, c), qMakePair(b, d), qMakePair(d, e)}) {
            QCOMPARE(rectGapPx(visualRectPx(once[pair.first], false),
                               visualRectPx(once[pair.second], false)), 10.);
        }
        QCOMPARE(Layout::arrange(once, {}, items.keys()), once);
    }

    void avoidControllerRowBreak()
    {
        const Layout::Target c{"c", {}}, z1{"ctrl", "1"}, z2{"ctrl", "2"}, d{"d", {}};
        const Layout::Items items{{c, {.1, .1, .2, .1}}, {z1, {.4, .1, .2, .1}},
                                  {z2, {.1, .5, .2, .1}}, {d, {.4, .5, .2, .1}}};
        const auto once = Layout::arrange(items, {}, items.keys());
        QCOMPARE(once[z1].y, once[z2].y);
        QVERIFY(once[z1].x < once[z2].x);
        QVERIFY(once[c].y < once[z1].y || once[c].x < once[z1].x);
        QVERIFY(once[d].y > once[z2].y || once[d].x > once[z2].x);
        QCOMPARE(Layout::arrange(once, {}, items.keys()), once);
    }

    void randomizedRows()
    {
        using T = Layout::Target;
        std::mt19937 rng(20261228);
        std::uniform_real_distribution<double> unit(0, 1);
        for (int sample = 0; sample < 1000; ++sample) {
            Layout::Items items;
            Layout::Order participants;
            QList<Layout::Order> objects;
            std::set<T> rings;
            const int count = 4 + int(rng() % 12);
            for (int i = 0; i < count; ++i) {
                const T t = i >= 4 && i % 3
                    ? T{QString("ctrl%1").arg(i % 2), QString::number(i)}
                    : T{QString::number(i), {}};
                const double w = .14 + unit(rng) * .45;
                const double h = .14 + unit(rng) * .45;
                Placement p{unit(rng) - w / 2, unit(rng) - h / 2, w, h, unit(rng) * 360};
                if (rng() % 4 == 0) {
                    p = Shape::roundPlacement(p, !t.zone.isEmpty());
                    rings.insert(t);
                }
                items.insert(t, Layout::constrained(p, false, !t.zone.isEmpty()));
                participants.append(t);
                if (i == 1 || (i == 2 && sample % 2)) {
                    objects.first().append(t);
                } else {
                    objects.append({t});
                }
            }
            if (sample % 3 == 0) {
                const T empty{"ctrl0", "empty"};
                items.insert(empty, {.2, .2, .05, .05, 0});
                objects.first().append(empty);
            }
            const Layout::Groups groups{{"pair", {"Desk", objects.first()}}};
            Layout::Order selection;
            if (sample % 4 == 0 && objects.size() >= 3) {
                selection = objects.first() + objects.last();
                objects = {objects.first(), objects.last()};
            }
            const auto isRing = [&](const T &t) { return rings.count(t) > 0; };
            const auto once = Layout::arrange(items, groups, participants, selection, isRing);
            const auto context = QString("Sample %1").arg(sample);
            QVERIFY2(once != items, qPrintable(context));
            Layout::Items restored;
            for (auto it = once.cbegin(); it != once.cend(); ++it) {
                const auto bytes = QJsonDocument(Layout::json(it.value())).toJson(QJsonDocument::Compact);
                QVERIFY2(Layout::placementFromJson(QJsonDocument::fromJson(bytes).object(),
                    &restored[it.key()], nullptr, !it.key().zone.isEmpty()), qPrintable(context));
                QCOMPARE(it->rotation, items[it.key()].rotation);
                if (!selection.isEmpty() && !selection.contains(it.key())) {
                    QCOMPARE(it.value(), items[it.key()]);
                }
            }
            QVERIFY2(Layout::arrange(once, groups, participants, selection, isRing) == once,
                     qPrintable(context));
            QVERIFY2(Layout::arrange(restored, groups, participants, selection, isRing) == restored,
                     qPrintable(context));

            const auto anchor = participants.first();
            const double scale = once[anchor].width / items[anchor].width;
            QVERIFY(scale > 0 && scale <= 1);
            QList<QRectF> occupied;
            for (const auto &members : std::as_const(objects)) {
                QRectF box;
                const auto base = members.first();
                for (const auto &t : members) {
                    const auto &p = once[t];
                    QCOMPARE(p.width, items[t].width * scale);
                    QCOMPARE(p.height, items[t].height * scale);
                    QVERIFY(std::abs(p.x - once[base].x - scale * (items[t].x - items[base].x)) < 1e-12);
                    QVERIFY(std::abs(p.y - once[base].y - scale * (items[t].y - items[base].y)) < 1e-12);
                    box |= visualRectPx(p, isRing(t));
                }
                QVERIFY2(QRectF(-1e-6, -1e-6, 320.000002, 200.000002).contains(box), qPrintable(context));
                for (const auto &other : std::as_const(occupied)) {
                    QVERIFY2(rectGapPx(box, other) >= 9.9, qPrintable(context));
                }
                occupied.append(box);
            }
        }

        // Exercise the paths that cannot shrink freely. Each fixture has a
        // known full-size solution, so returning the input is not sufficient.
        const T a{"a", {}}, b{"b", {}}, c{"c", {}}, d{"d", {}}, e{"e", {}};
        const T z1{"ctrl", "1"}, z2{"ctrl", "2"};
        for (int sample = 0; sample < 300; ++sample) {
            const auto context = QString("Constrained sample %1").arg(sample);
            Layout::Items items;
            const bool strips = sample % 3 == 0;
            double expectedGap = 10;
            if (strips) {
                const double w = .93 + .05 * unit(rng);
                const double angle = 35 + 20 * unit(rng) + 90 * (rng() % 4);
                const Placement p{.5 - w / 2, .49, w, .02, angle};
                items = {{a, p}, {b, p}};
            } else if (sample % 3 == 1) {
                const double w = .52 + .04 * unit(rng);
                const double h = .44 + .03 * unit(rng);
                const double v = .33 + .035 * unit(rng);
                // The last strip shares a row with a wide and a narrow device.
                if (w + v + .02 + 2 * 10. / 320 > 1) {
                    expectedGap = 2;
                }
                items = {{a, {.1, .5 - h / 2, w, h}}, {b, {.2, .5 - h / 2, w, h}},
                         {c, {.4, .5 - h / 2, v, h}}, {d, {.5, .5 - h / 2, v, h}},
                         {e, {.8, .49, .02, .02}}};
            } else {
                const double w = .23 + .07 * unit(rng);
                items = {{a, {.1, .1, w, .1}}, {z1, {.5, .1, w, .1}},
                         {z2, {.1, .5, w, .1}}, {b, {.5, .5, w, .1}}};
            }
            const auto once = Layout::arrange(items, {}, items.keys());
            QVERIFY2(once != items, qPrintable(context));
            Layout::Items restored;
            for (const auto &t : items.keys()) {
                const auto &p = once[t];
                const auto bytes = QJsonDocument(Layout::json(p)).toJson(QJsonDocument::Compact);
                QVERIFY2(Layout::placementFromJson(QJsonDocument::fromJson(bytes).object(),
                    &restored[t], nullptr, !t.zone.isEmpty()), qPrintable(context));
                QCOMPARE(p.width, items[t].width);
                QCOMPARE(p.height, items[t].height);
                QCOMPARE(p.rotation, items[t].rotation);
                const auto box = visualRectPx(p, false);
                QVERIFY2(QRectF(-1e-6, -1e-6, 320.000002, 200.000002).contains(box), qPrintable(context));
                for (const auto &other : items.keys()) {
                    if (other < t) {
                        QVERIFY2(!Layout::overlaps(p, once[other]), qPrintable(context));
                        if (!strips) {
                            QVERIFY2(rectGapPx(box, visualRectPx(once[other], false)) >= expectedGap - 1e-6,
                                     qPrintable(context));
                        }
                    }
                }
            }
            if (strips) {
                // Project the two parallel strips onto their common normal in pixel space.
                const double angle = qDegreesToRadians(once[a].rotation);
                const double x = std::sin(angle), y = -std::cos(angle);
                const double offset = (once[b].x - once[a].x) * x + (once[b].y - once[a].y) * y;
                const double gap = (std::abs(offset) - once[a].height) / std::hypot(x / 320, y / 200);
                QVERIFY2(gap >= 9.9, qPrintable(context));
            } else if (items.contains(z1)) {
                QCOMPARE(once[z1].y, once[z2].y);
            }
            QCOMPARE(Layout::arrange(once, {}, once.keys()), once);
            QCOMPARE(Layout::arrange(restored, {}, restored.keys()), restored);
        }
    }
};

int runArrangeTests(int argc, char **argv)
{
    ArrangeTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "arrange_tests.moc"
