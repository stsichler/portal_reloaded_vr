#include "arms.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace
{
    // studiohdr_t (version 49): checksum, name, bone count and offset of the bones; mstudiobone_t:
    // 0xD8 bytes, +0 offset of its name (from the bone), +4 parent, +0x60 the inverse of its bind
    // pose (matrix3x4_t), +0xA4 kind and +0xA8 offset (from the bone) of its rule, if the game computes
    // it. mstudioattachment_t: 0x5C bytes, +8 bone, +0xC place in it (matrix3x4_t).
    constexpr int kStudio_Checksum = 0x08;
    constexpr int kStudio_Name = 0x0C; // char[64]
    constexpr int kStudio_BoneCount = 0x9C;
    constexpr int kStudio_BoneIndex = 0xA0;
    constexpr int kBone_Size = 0xD8;
    constexpr int kBone_Parent = 4;
    constexpr int kBone_PoseToBone = 0x60;
    constexpr int kBone_ProcType = 0xA4;
    constexpr int kBone_ProcIndex = 0xA8;
    constexpr int kStudio_AttachmentCount = 0xF0;
    constexpr int kStudio_AttachmentIndex = 0xF4;
    constexpr int kAttachment_Size = 0x5C;
    constexpr int kAttachment_Bone = 8;
    constexpr int kAttachment_Local = 0xC;
    // The rule "aim at an attachment" (the robots' pistons), mstudioaimatbone_t: +0 parent, +4
    // attachment, +8 the bone's axis that points there, +0x14 its axis up, +0x20 place in the parent.
    constexpr int kProc_AimAtAttachment = 4;
    constexpr int kAimAt_Attachment = 4;
    constexpr int kAimAt_Aim = 8;
    constexpr int kAimAt_Up = 0x14;
    constexpr int kAimAt_Base = 0x20;

    // Body measures in meters, estimated for an adult. The head turns around a joint behind and
    // below the eyes (HMD), on a neck that bends half as far as the head tilts: looking down, the
    // head moves forward and down from the shoulders. Upright, the shoulders are 0.20 m below the
    // HMD and 0.02 m behind it.
    constexpr float kHeadJointBehindEyes = 0.08f;
    constexpr float kHeadJointBelowEyes = 0.03f;
    constexpr float kNeckLength = 0.12f; // from the head joint down to the base of the neck
    constexpr float kShoulderBelowNeck = 0.05f;
    constexpr float kShoulderBeforeNeck = 0.06f;
    constexpr float kShoulderHalfWidth = 0.17f;
    constexpr float kMaxStretch = 1.6f; // of the arm, to reach the hand

    // The body height (cm) all the above is for: Stefan's, who set them. Other heights scale them
    // all, the hands around the grip, so the controllers stay where they are in them.
    constexpr float kMeasuresBodyHeight = 182.0f;

    // Which part of an arm a bone moves with. Shoulder: clavicle and scapula, shrunk into the
    // shoulder joint; Hidden: shrunk into the eyes, where it can't be seen.
    enum class Part : uint8_t { Hidden, Shoulder, Upper, Fore, Hand };

    struct Mat3
    {
        Vector c[3]; // columns
        Vector operator*(const Vector &v) const { return c[0] * v.x + c[1] * v.y + c[2] * v.z; }
    };

    // What differs between the player models.
    struct Model
    {
        const char *bones[2][4]; // right, left: clavicle, upper arm, forearm, wrist
        float length, thickness, hand; // scales of the arm and the hand
        bool rigid; // the forearm is one stiff part: only a joint at the wrist turns with the hand
        // The right wrist in the frame of the hand (forward, left, up), at the gun's grip.
        Vector gripPosition, gripAxes[3];
    };

    const Model kModels[] = {
        // Single player. Its arms are short and thin for the player (Stefan: "almost starved"):
        // scaled. The grip is how the game's animation holds the gun, measured over 10 s of its idle
        // sway with the body facing the aim (2026-11-25). The measurement had the hand turned 10.3
        // degrees outward around up (Stefan: "about 10 degrees too far apart"): without that. Fixed,
        // as the measurement differed at every start.
        { { { "clavicle_R", "bicep_R", "elbow_R", "wrist_R" }, { "clavicle_L", "bicep_L", "elbow_L", "wrist_L" } },
          1.2f, 1.25f, 1.2f, false,
          { -0.187067f, 0.125073f, 1.50971f }, { { -0.9908f, 0.0f, 0.1354f }, { -0.0031f, -0.9997f, -0.0230f }, { 0.1354f, -0.0232f, 0.9905f } } },
        // Coop. The robots' arms (37 and 39 units) are longer than the player's, scaled to the length
        // of those above. All models hold the gun by its bone weapon_bone: the grips are the one
        // above, by where the wrist is to that bone in each model's portalgun_standing_idle.
        // Atlas (ballbot, blue). It has no clavicle: the plate over the shoulder.
        { { { "R_clavPlate_joint", "bicep_R", "elbow_R", "wrist_R" }, { "L_clavPlate_joint", "bicep_L", "elbow_L", "wrist_L" } },
          0.68f, 0.68f, 1.0f, true,
          { 1.17392f, 0.08949f, -0.46776f }, { { -0.93936f, -0.34275f, -0.01313f }, { 0.33832f, -0.91931f, -0.20089f }, { 0.05684f, -0.19315f, 0.97944f } } },
        // P-body (eggbot, orange)
        { { { "clavicle_A_R", "bicep_A_R", "elbow_A_R", "wrist_A_R" }, { "clavicle_A_L", "bicep_A_L", "elbow_A_L", "wrist_A_L" } },
          0.64f, 0.64f, 1.0f, true,
          { -2.09502f, -0.88315f, 0.31185f }, { { -0.97425f, -0.20903f, -0.08464f }, { 0.20794f, -0.97788f, 0.02298f }, { -0.08755f, 0.00481f, 0.99613f } } },
    };

    struct Skeleton
    {
        const Model *model = nullptr;
        const void *studioHdr = nullptr;
        int checksum = 0, count = 0; // to tell another model loaded at the same address
        bool valid = false;
        int bicep[2] = {}, elbow[2] = {}, wrist[2] = {}; // 0 = right, 1 = left
        int weapon = -1;
        std::vector<Part> part;
        std::vector<uint8_t> side;
        // Of a bone of the left arm: its counterpart on the right, or -1, and its axes seen from the
        // mirrored ones of that (Minus() where they are just turned around).
        std::vector<int> mirrorOf;
        std::vector<Mat3> mirrorAxes;
        // A piston: its bone points at a place in another one. aim and up in the bone's axes; up also
        // in the parent's, turned by the bone's place in it (bind pose), as the game turns it.
        struct Piston
        {
            int bone, parent, target;
            Vector aim, up, upInParent, base, targetBase;
        };
        std::vector<Piston> pistons;
        std::vector<int> hand[2]; // the wrist and the bones hanging on it
        struct Tip
        {
            int bone, parent;
        };
        std::vector<Tip> tips[2]; // the fingers' last joints: their tips lie beyond
    };

    // One per player model: in coop each local player draws its own robot. g_Skeleton: that of the
    // model last given to Apply (only Load changes g_Skeletons, and Apply sets g_Skeleton anew).
    constexpr size_t kMaxSkeletons = 8;
    std::vector<Skeleton> g_Skeletons;
    const Skeleton *g_Skeleton = nullptr;
    std::set<std::string> g_LoggedModels; // each model's message only once

    Mat3 operator*(const Mat3 &a, const Mat3 &b) { return { a * b.c[0], a * b.c[1], a * b.c[2] }; }

    Mat3 Transposed(const Mat3 &m)
    {
        return { Vector(m.c[0].x, m.c[1].x, m.c[2].x), Vector(m.c[0].y, m.c[1].y, m.c[2].y), Vector(m.c[0].z, m.c[1].z, m.c[2].z) };
    }

    Mat3 Identity() { return { Vector(1, 0, 0), Vector(0, 1, 0), Vector(0, 0, 1) }; }
    Mat3 Minus() { return { Vector(-1, 0, 0), Vector(0, -1, 0), Vector(0, 0, -1) }; }

    Vector Unit(const Vector &v)
    {
        const float length = VectorLength(v);
        return length > 0 ? v * (1.0f / length) : v;
    }

    Vector Column(const matrix3x4_t &m, int c) { return Vector(m[0][c], m[1][c], m[2][c]); }

    void SetColumn(matrix3x4_t &m, int c, const Vector &v)
    {
        m[0][c] = v.x;
        m[1][c] = v.y;
        m[2][c] = v.z;
    }

    Mat3 Rotation(const matrix3x4_t &m) { return { Column(m, 0), Column(m, 1), Column(m, 2) }; }

    void Set(matrix3x4_t &m, const Mat3 &linear, const Vector &position)
    {
        for (int c = 0; c < 3; ++c)
            SetColumn(m, c, linear.c[c]);
        SetColumn(m, 3, position);
    }

    // The shortest rotation from one direction to another (both of length 1).
    Mat3 RotationBetween(const Vector &from, const Vector &to)
    {
        const Vector axis = CrossProduct(from, to);
        const float s = VectorLength(axis), c = DotProduct(from, to);
        if (s < 1e-6f)
            return Identity();
        const Vector k = axis * (1.0f / s);
        const auto rotate = [&](const Vector &v) { return v * c + CrossProduct(k, v) * s + k * (DotProduct(k, v) * (1 - c)); };
        return { rotate(Vector(1, 0, 0)), rotate(Vector(0, 1, 0)), rotate(Vector(0, 0, 1)) };
    }

    // Scales by along in the direction n (length 1), by across perpendicular to it.
    Mat3 ScaleAlong(const Vector &n, float along, float across)
    {
        const float f = along - across;
        return { Vector(across, 0, 0) + n * (n.x * f), Vector(0, across, 0) + n * (n.y * f), Vector(0, 0, across) + n * (n.z * f) };
    }

    // Turns by angle (radians) around the axis n (length 1).
    Mat3 RotationAround(const Vector &n, float angle)
    {
        const float s = std::sin(angle), c = std::cos(angle);
        const auto rotate = [&](const Vector &v) { return v * c + CrossProduct(n, v) * s + n * (DotProduct(n, v) * (1 - c)); };
        return { rotate(Vector(1, 0, 0)), rotate(Vector(0, 1, 0)), rotate(Vector(0, 0, 1)) };
    }

    Mat3 Scaled(const Mat3 &m, float factor) { return { m.c[0] * factor, m.c[1] * factor, m.c[2] * factor }; }

    // Moves the bone as v -> to + linear * (v - from) moves the points of the world.
    void Move(matrix3x4_t &m, const Mat3 &linear, const Vector &from, const Vector &to)
    {
        Set(m, linear * Rotation(m), to + linear * (Column(m, 3) - from));
    }

    Mat3 Axes(const Arms::Frame &frame) { return { frame.forward, frame.left, frame.up }; }

    void Orthonormalize(Vector axes[3])
    {
        axes[0] = Unit(axes[0]);
        axes[1] = Unit(axes[1] - axes[0] * DotProduct(axes[0], axes[1]));
        axes[2] = CrossProduct(axes[0], axes[1]);
    }

    const uint8_t *Bone(const uint8_t *hdr, int index)
    {
        return hdr + *reinterpret_cast<const int *>(hdr + kStudio_BoneIndex) + index * kBone_Size;
    }

    int Parent(const uint8_t *hdr, int index) { return *reinterpret_cast<const int *>(Bone(hdr, index) + kBone_Parent); }

    // The bone in the model's bind pose.
    void BindPose(const uint8_t *hdr, int index, Mat3 &axes, Vector &position)
    {
        const matrix3x4_t &poseToBone = *reinterpret_cast<const matrix3x4_t *>(Bone(hdr, index) + kBone_PoseToBone);
        axes = Transposed(Rotation(poseToBone));
        position = -(axes * Column(poseToBone, 3));
    }

    // The counterparts of the left arm's bones on the right, by the bind pose: the models are the same
    // on both sides there (measured), but not the bones' names and axes. Those of the same name
    // first; several bones can be in one place.
    int FindMirrors(const uint8_t *hdr, Skeleton &skeleton)
    {
        const int count = skeleton.count;
        skeleton.mirrorOf.assign(count, -1);
        skeleton.mirrorAxes.assign(count, Minus());
        std::vector<Mat3> axes(count);
        std::vector<Vector> positions(count);
        for (int i = 0; i < count; ++i)
            BindPose(hdr, i, axes[i], positions[i]);
        const Vector right = positions[skeleton.bicep[0]], left = positions[skeleton.bicep[1]];
        const Vector normal = Unit(left - right), center = (left + right) * 0.5f;
        const auto mirror = [&normal](const Vector &v) { return v - normal * (2 * DotProduct(v, normal)); };

        std::vector<bool> used(count, false);
        const auto name = [&](int i) { return std::string(reinterpret_cast<const char *>(Bone(hdr, i) + *reinterpret_cast<const int *>(Bone(hdr, i)))); };
        const auto fits = [&](int l, int r) { return !used[r] && skeleton.side[r] == 0 && skeleton.part[r] == skeleton.part[l]; };
        const auto distance = [&](int l, int r) { return VectorLength(center + mirror(positions[r] - center) - positions[l]); };
        int mirrored = 0;
        for (const bool byName : { true, false })
        {
            for (int l = 0; l < count; ++l)
            {
                if (skeleton.part[l] == Part::Hidden || skeleton.side[l] != 1 || skeleton.mirrorOf[l] >= 0)
                    continue;
                int best = -1;
                // Left bones are mostly named like the right ones with L for R: bicep_L,
                // lowArmL_twist0_0, LupperArmTwistJNT, LscapAJNT.
                std::string wanted = name(l);
                if (wanted.size() > 2 && wanted.compare(wanted.size() - 2, 2, "_L") == 0)
                    wanted[wanted.size() - 1] = 'R';
                else if (wanted.compare(0, 6, "lowArm") == 0 && wanted.size() > 6 && wanted[6] == 'L')
                    wanted[6] = 'R';
                else if (!wanted.empty() && wanted[0] == 'L')
                    wanted[0] = 'R';
                for (int r = 0; r < count; ++r)
                {
                    if (!fits(l, r) || (byName ? name(r) != wanted : distance(l, r) > 1.0f || (best >= 0 && distance(l, r) >= distance(l, best))))
                        continue;
                    best = r;
                }
                if (best < 0)
                    continue;
                used[best] = true;
                skeleton.mirrorOf[l] = best;
                ++mirrored;
                const Mat3 image = { mirror(axes[best].c[0]), mirror(axes[best].c[1]), mirror(axes[best].c[2]) };
                const Mat3 relation = Transposed(image) * axes[l];
                // Small differences are the modeller's, not another convention.
                const float turned = relation.c[0].x + relation.c[1].y + relation.c[2].z;
                if (turned > -2.9f)
                    skeleton.mirrorAxes[l] = relation;
            }
        }
        return mirrored;
    }

    // The pistons between two parts of the arm that is drawn; those to the hidden shoulder hide in it.
    void FindPistons(const uint8_t *hdr, Skeleton &skeleton)
    {
        const auto visible = [&](int i) { return i >= 0 && i < skeleton.count && skeleton.part[i] != Part::Hidden && skeleton.part[i] != Part::Shoulder; };
        const int attachments = *reinterpret_cast<const int *>(hdr + kStudio_AttachmentCount);
        for (int i = 0; i < skeleton.count; ++i)
        {
            const uint8_t *bone = Bone(hdr, i);
            if (!visible(i) || *reinterpret_cast<const int *>(bone + kBone_ProcType) != kProc_AimAtAttachment)
                continue;
            const uint8_t *rule = bone + *reinterpret_cast<const int *>(bone + kBone_ProcIndex);
            const int index = *reinterpret_cast<const int *>(rule + kAimAt_Attachment);
            if (index < 0 || index >= attachments)
                continue;
            const uint8_t *attachment = hdr + *reinterpret_cast<const int *>(hdr + kStudio_AttachmentIndex) + index * kAttachment_Size;
            Skeleton::Piston piston;
            piston.bone = i;
            piston.parent = *reinterpret_cast<const int *>(rule);
            piston.target = *reinterpret_cast<const int *>(attachment + kAttachment_Bone);
            piston.aim = *reinterpret_cast<const Vector *>(rule + kAimAt_Aim);
            piston.up = *reinterpret_cast<const Vector *>(rule + kAimAt_Up);
            piston.base = *reinterpret_cast<const Vector *>(rule + kAimAt_Base);
            piston.targetBase = Column(*reinterpret_cast<const matrix3x4_t *>(attachment + kAttachment_Local), 3);
            if (visible(piston.parent) && visible(piston.target))
            {
                // Without the turn up is off by up to 12 degrees around the aim (P-body, against
                // its bind pose; with it 1).
                Mat3 boneAxes, parentAxes;
                Vector position;
                BindPose(hdr, i, boneAxes, position);
                BindPose(hdr, piston.parent, parentAxes, position);
                piston.upInParent = (Transposed(parentAxes) * boneAxes) * piston.up;
                skeleton.pistons.push_back(piston);
            }
            else
                skeleton.part[i] = Part::Shoulder;
        }
    }

    // The model's skeleton, read once and kept.
    const Skeleton &Load(const void *studioHdr)
    {
        const auto hdr = static_cast<const uint8_t *>(studioHdr);
        const int checksum = *reinterpret_cast<const int *>(hdr + kStudio_Checksum);
        const int count = *reinterpret_cast<const int *>(hdr + kStudio_BoneCount);
        auto known = std::find_if(g_Skeletons.begin(), g_Skeletons.end(), [&](const Skeleton &s) { return s.studioHdr == studioHdr; });
        if (known != g_Skeletons.end() && known->checksum == checksum && known->count == count)
            return *known;
        if (known == g_Skeletons.end())
        {
            if (g_Skeletons.size() >= kMaxSkeletons)
                g_Skeletons.erase(g_Skeletons.begin());
            known = g_Skeletons.emplace(g_Skeletons.end());
        }
        Skeleton &skeleton = *known;
        skeleton = {};
        skeleton.studioHdr = studioHdr;
        skeleton.checksum = checksum;
        skeleton.count = count;
        const std::string model(reinterpret_cast<const char *>(hdr + kStudio_Name), strnlen(reinterpret_cast<const char *>(hdr + kStudio_Name), 64));
        const bool log = g_LoggedModels.insert(model).second;
        const auto find = [&](const char *name)
        {
            for (int i = 0; i < count; ++i)
            {
                const uint8_t *bone = Bone(hdr, i);
                if (!strcmp(reinterpret_cast<const char *>(bone + *reinterpret_cast<const int *>(bone)), name))
                    return i;
            }
            return -1;
        };
        int clavicle[2];
        for (const Model &candidate : kModels)
        {
            bool complete = true;
            for (int s = 0; s < 2; ++s)
            {
                clavicle[s] = find(candidate.bones[s][0]);
                skeleton.bicep[s] = find(candidate.bones[s][1]);
                skeleton.elbow[s] = find(candidate.bones[s][2]);
                skeleton.wrist[s] = find(candidate.bones[s][3]);
                complete = complete && clavicle[s] >= 0 && skeleton.bicep[s] >= 0 && skeleton.elbow[s] >= 0 && skeleton.wrist[s] >= 0;
            }
            if (complete)
            {
                skeleton.model = &candidate;
                break;
            }
        }
        const int weapon = skeleton.weapon = find("weapon_bone");
        if (!skeleton.model || weapon < 0)
        {
            if (log)
                std::cout << "[Arms] " << model << " has no arm bones as needed (" << count << " bones), no arms\n";
            return skeleton;
        }

        // A bone moves with the nearest of these it hangs on. The weapon bone carries the
        // game's third-person gun: hidden.
        skeleton.part.assign(count, Part::Hidden);
        skeleton.side.assign(count, 0);
        for (int i = 0; i < count; ++i)
        {
            if (i == weapon)
                continue;
            for (int j = i; j >= 0; j = Parent(hdr, j))
            {
                int s = 0;
                Part part = Part::Hidden;
                for (; s < 2 && part == Part::Hidden; ++s)
                {
                    if (j == skeleton.wrist[s])
                        part = Part::Hand;
                    else if (j == skeleton.elbow[s])
                        part = Part::Fore;
                    else if (j == skeleton.bicep[s])
                        part = Part::Upper;
                    else if (j == clavicle[s])
                        part = Part::Shoulder;
                }
                if (part != Part::Hidden)
                {
                    skeleton.part[i] = part;
                    skeleton.side[i] = static_cast<uint8_t>(s - 1);
                    break;
                }
            }
        }
        const int mirrored = FindMirrors(hdr, skeleton);
        FindPistons(hdr, skeleton);
        for (int s = 0; s < 2; ++s)
        {
            skeleton.hand[s].clear();
            skeleton.tips[s].clear();
        }
        for (int i = 0; i < count; ++i)
        {
            if (skeleton.part[i] != Part::Hand || *reinterpret_cast<const int *>(Bone(hdr, i) + kBone_ProcType) == kProc_AimAtAttachment)
                continue;
            skeleton.hand[skeleton.side[i]].push_back(i);
            bool leaf = i != skeleton.wrist[skeleton.side[i]];
            for (int j = 0; j < count && leaf; ++j)
                leaf = Parent(hdr, j) != i;
            if (leaf)
                skeleton.tips[skeleton.side[i]].push_back({ i, Parent(hdr, i) });
        }
        skeleton.valid = true;
        if (log)
            std::cout << "[Arms] " << model << ": arm bones found (" << count << " bones, " << mirrored << " on the left with a counterpart, "
                      << skeleton.hand[0].size() << " in the right hand, " << skeleton.tips[0].size() << " fingertips, " << skeleton.pistons.size() << " pistons)\n";
        return skeleton;
    }

    struct ArmPose
    {
        bool valid = false;
        Vector shoulder, shoulderBefore, elbow, elbowBefore, foreDirection;
        Mat3 upper, fore; // the points of the upper arm and forearm, from where they were
        float foreLength = 0;
        float twist = 0; // radians the wrist turns the forearm further, around foreDirection
        Mat3 wristAxes;
        Vector wrist;
        matrix3x4_t wristBefore;
    };

    // The component of v perpendicular to n (length 1).
    Vector Across(const Vector &v, const Vector &n) { return v - n * DotProduct(v, n); }

    // Two bones from the shoulder to the wrist, the elbow bent down, outward and back; body: the
    // player's body height over kMeasuresBodyHeight.
    ArmPose SolveArm(const matrix3x4_t *bones, int s, const Vector &shoulder, const Mat3 &wristAxes, Vector wrist,
                     const Vector &forward, const Vector &outward, const Vector &up, float body)
    {
        const Skeleton &skeleton = *g_Skeleton;
        const float length = skeleton.model->length * body, thickness = skeleton.model->thickness * body;
        ArmPose pose;
        const matrix3x4_t &wristBefore = bones[skeleton.wrist[s]];
        const Vector s0 = Column(bones[skeleton.bicep[s]], 3), e0 = Column(bones[skeleton.elbow[s]], 3), w0 = Column(wristBefore, 3);
        const float upper0 = VectorLength(e0 - s0), fore0 = VectorLength(w0 - e0);
        const Vector toWrist = wrist - shoulder;
        const float distance = VectorLength(toWrist);
        if (upper0 < 0.1f || fore0 < 0.1f || distance < 0.1f)
            return pose;

        const float stretch = std::clamp(distance / ((upper0 + fore0) * length), 1.0f, kMaxStretch);
        const float upper = upper0 * length * stretch, fore = fore0 * length * stretch;
        const float d = std::clamp(distance, std::fabs(upper - fore) + 0.01f, upper + fore);
        const Vector direction = toWrist * (1.0f / distance);
        wrist = shoulder + direction * d; // out of reach: at the end of the arm

        // With the hand behind the shoulder, the more backward: otherwise, down there, what is left
        // of down-and-back across the arm points forward (Stefan: the elbow flipped forward).
        const float behind = (std::max)(0.0f, -DotProduct(direction, forward));
        Vector bend = Across(outward * 0.6f - up - forward * (0.3f + 3.0f * behind), direction);
        bend = VectorLength(bend) > 1e-3f ? Unit(bend) : -up;
        const float along = (upper * upper - fore * fore + d * d) / (2 * d);
        const Vector elbow = shoulder + direction * along + bend * std::sqrt((std::max)(0.0f, upper * upper - along * along));

        // The upper arm turned around its length so that the elbow bends around the same axis of it
        // as in the animation: the shortest turn would keep the animation's twist, which on the
        // left (mirrored across the aim) changes as the gun turns.
        const Vector upperDirection = Unit(elbow - shoulder);
        const Vector hinge0 = CrossProduct(Unit(e0 - s0), Unit(w0 - e0));
        Mat3 upperTurn = RotationBetween(Unit(e0 - s0), upperDirection);
        if (VectorLength(hinge0) > 0.1f)
        {
            Vector before[3] = { e0 - s0, hinge0, Vector() }, after[3] = { upperDirection, CrossProduct(bend, direction), Vector() };
            Orthonormalize(before);
            Orthonormalize(after);
            upperTurn = Mat3{ after[0], after[1], after[2] } * Transposed(Mat3{ before[0], before[1], before[2] });
        }
        pose.upper = ScaleAlong(upperDirection, upper / upper0, thickness) * upperTurn;
        const Vector foreDirection = Unit(wrist - elbow);
        const Mat3 foreTurn = RotationBetween(Unit(upperTurn * (w0 - e0)), foreDirection) * upperTurn;
        pose.fore = ScaleAlong(foreDirection, fore / fore0, thickness) * foreTurn;

        // The wrist turned around the forearm against how the animation had it: the axis of the
        // wrist most across the forearm, carried along with the forearm, and where the hand has it.
        const Vector foreBefore = Unit(w0 - e0);
        int across = 0;
        for (int c = 1; c < 3; ++c)
        {
            if (std::fabs(DotProduct(Column(wristBefore, c), foreBefore)) < std::fabs(DotProduct(Column(wristBefore, across), foreBefore)))
                across = c;
        }
        const Vector carried = Across(foreTurn * Column(wristBefore, across), foreDirection);
        const Vector wanted = Across(wristAxes.c[across], foreDirection);
        pose.twist = std::atan2(DotProduct(foreDirection, CrossProduct(carried, wanted)), DotProduct(carried, wanted));

        pose.valid = true;
        pose.shoulder = shoulder;
        pose.shoulderBefore = s0;
        pose.elbow = elbow;
        pose.elbowBefore = e0;
        pose.foreDirection = foreDirection;
        pose.foreLength = fore;
        pose.wrist = wrist;
        pose.wristAxes = wristAxes;
        pose.wristBefore = wristBefore;
        return pose;
    }
}

bool Arms::Apply(const void *studioHdr, matrix3x4_t *bones, const Input &input)
{
    if (!studioHdr || !bones)
        return false;
    g_Skeleton = &Load(studioHdr);
    const Skeleton &skeleton = *g_Skeleton;
    if (!skeleton.valid)
        return false;

    // The left arm as the mirror image of the right one, which holds the gun, across the aim's
    // vertical plane: so the left hand holds its controller as the right one holds the gun, and
    // the left forearm's twist starts from there (the animation's left hand holds the gun from
    // below, half a turn away). Positions mirrored; axes mirrored, then as in the model's bind pose.
    {
        const Vector normal = input.aim.left;
        const Vector center = (Column(bones[skeleton.bicep[0]], 3) + Column(bones[skeleton.bicep[1]], 3)) * 0.5f;
        const auto mirror = [&normal](const Vector &v) { return v - normal * (2 * DotProduct(v, normal)); };
        for (size_t i = 0; i < skeleton.mirrorOf.size(); ++i)
        {
            const int partner = skeleton.mirrorOf[i];
            if (partner < 0)
                continue;
            const matrix3x4_t &right = bones[partner];
            const Mat3 image = { mirror(Column(right, 0)), mirror(Column(right, 1)), mirror(Column(right, 2)) };
            Set(bones[i], image * skeleton.mirrorAxes[i], center + mirror(Column(right, 3) - center));
        }
    }

    const float yaw = DEG2RAD(input.headYaw);
    const Vector forward(std::cos(yaw), std::sin(yaw), 0), left(-std::sin(yaw), std::cos(yaw), 0), up(0, 0, 1);
    const float meter = input.unitsPerMeter;
    const float body = std::clamp(input.bodyHeight / kMeasuresBodyHeight, 0.5f, 2.0f);
    const Model &model = *skeleton.model;
    const float handSize = model.hand * body;

    // The grip of the right wrist, and its mirror image for the left one: mirrored in the hand's
    // frame (left to right), the axes as in the model's bind pose.
    Vector gripAxes[3] = { model.gripAxes[0], model.gripAxes[1], model.gripAxes[2] };
    Orthonormalize(gripAxes);
    const Mat3 grip = { gripAxes[0], gripAxes[1], gripAxes[2] };
    const auto mirror = [](const Vector &v) { return Vector(v.x, -v.y, v.z); };
    const Mat3 gripLeft = Mat3{ mirror(grip.c[0]), mirror(grip.c[1]), mirror(grip.c[2]) } * skeleton.mirrorAxes[skeleton.wrist[1]];

    // The base of the neck, from the head's pose: the neck points halfway between straight up and
    // the head's up.
    const float bodyMeter = meter * body;
    const Vector headJoint = input.head - input.headForward * (kHeadJointBehindEyes * bodyMeter) - input.headUp * (kHeadJointBelowEyes * bodyMeter);
    const Vector halfway = up + input.headUp;
    const Vector neckUp = VectorLength(halfway) > 0.1f ? Unit(halfway) : up;
    const Vector neck = headJoint - neckUp * (kNeckLength * bodyMeter);

    ArmPose poses[2];
    for (int s = 0; s < 2; ++s)
    {
        const Frame &hand = (s == 0) == input.gunInRightHand ? input.gunHand : input.otherHand;
        const Mat3 handAxes = Axes(hand);
        const Mat3 wristAxes = handAxes * (s == 0 ? grip : gripLeft);
        // The grip stays at the controller: the wrist moves away from it as the hand grows.
        const Vector wrist = hand.origin + handAxes * ((s == 0 ? model.gripPosition : mirror(model.gripPosition)) * body);
        const Vector outward = s == 0 ? -left : left;
        const Vector shoulder = neck - up * (kShoulderBelowNeck * bodyMeter) + forward * (kShoulderBeforeNeck * bodyMeter) + outward * (kShoulderHalfWidth * bodyMeter);
        poses[s] = SolveArm(bones, s, shoulder, wristAxes, wrist, forward, outward, up, body);
        if (!poses[s].valid)
            return false;
    }

    const Mat3 none = { Vector(0, 0, 0), Vector(0, 0, 0), Vector(0, 0, 0) };
    for (size_t i = 0; i < skeleton.part.size(); ++i)
    {
        matrix3x4_t &bone = bones[i];
        const ArmPose &pose = poses[skeleton.side[i]];
        switch (skeleton.part[i])
        {
        case Part::Hidden:
            Set(bone, none, input.eyes);
            break;
        case Part::Shoulder:
            Set(bone, none, pose.shoulder);
            break;
        case Part::Upper:
            Move(bone, pose.upper, pose.shoulderBefore, pose.shoulder);
            break;
        case Part::Fore:
        {
            // The twist bones take a share of the wrist's turn, the more the closer to it.
            Move(bone, pose.fore, pose.elbowBefore, pose.elbow);
            float share = std::clamp(DotProduct(Column(bone, 3) - pose.elbow, pose.foreDirection) / pose.foreLength, 0.0f, 1.0f);
            if (model.rigid)
                share = share > 0.9f ? 1.0f : 0.0f;
            if (static_cast<int>(i) != skeleton.elbow[skeleton.side[i]])
                Move(bone, RotationAround(pose.foreDirection, pose.twist * share), pose.elbow, pose.elbow);
            break;
        }
        case Part::Hand:
        {
            // Where it was relative to the wrist, now relative to the wrist in the hand.
            const Mat3 toWrist = Transposed(Rotation(pose.wristBefore));
            const Mat3 axes = toWrist * Rotation(bone);
            const Vector position = toWrist * (Column(bone, 3) - Column(pose.wristBefore, 3));
            Set(bone, Scaled(pose.wristAxes * axes, handSize), pose.wrist + pose.wristAxes * (position * handSize));
            break;
        }
        }
    }

    // The pistons' two halves point at each other again, as the game does it for its own pose.
    for (const auto &piston : skeleton.pistons)
    {
        const matrix3x4_t &parent = bones[piston.parent], &target = bones[piston.target];
        const Vector position = Column(parent, 3) + Rotation(parent) * piston.base;
        const Vector direction = Unit(Column(target, 3) + Rotation(target) * piston.targetBase - position);
        Vector to[3] = { direction, Rotation(parent) * piston.upInParent, Vector() }, from[3] = { piston.aim, piston.up, Vector() };
        if (VectorLength(CrossProduct(to[0], to[1])) < 1e-3f)
            continue;
        Orthonormalize(to);
        Orthonormalize(from);
        const float size = skeleton.part[piston.bone] == Part::Hand ? handSize : model.thickness * body;
        Set(bones[piston.bone], Scaled(Mat3{ to[0], to[1], to[2] } * Transposed(Mat3{ from[0], from[1], from[2] }), size), position);
    }

    static bool logged = false;
    if (!logged)
    {
        std::cout << "[Arms] first frame with arms\n";
        logged = true;
    }
    return true;
}

bool Arms::Usable()
{
    return !g_Skeleton || g_Skeleton->valid;
}

void Arms::HandPoints(const matrix3x4_t *bones, size_t count, int side, std::vector<Vector> &points)
{
    if (!g_Skeleton)
        return;
    const Skeleton &skeleton = *g_Skeleton;
    if (!skeleton.valid || (side != 0 && side != 1) || count < skeleton.part.size())
        return;
    points.push_back(Column(bones[skeleton.wrist[side]], 3));
    for (const int bone : skeleton.hand[side])
    {
        if (bone != skeleton.wrist[side])
            points.push_back(Column(bones[bone], 3));
    }
    // A finger's last bone is as long as the one before it (the player model's: 0.7 to 1.2 units).
    for (const auto &tip : skeleton.tips[side])
    {
        const Vector joint = Column(bones[tip.bone], 3);
        points.push_back(joint + (joint - Column(bones[tip.parent], 3)));
    }
}
