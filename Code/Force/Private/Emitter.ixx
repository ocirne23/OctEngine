export module Force:Emitter;

import Core;
import Core.glm;

export class ForceSystem;

// RAII handle to a live emitter. Move-only. The setters write only the instance's own slot; create and destroy
// run under the system's create mutex.
export class ForceEmitter final
{
public:
    ForceEmitter() = default;
    ForceEmitter(ForceEmitter&& move) noexcept : m_handle(move.m_handle) { move.m_handle = 0; }
    ForceEmitter& operator=(ForceEmitter&& move) noexcept;
    ForceEmitter(const ForceEmitter&) = delete;
    ~ForceEmitter() { destroy(); }

    bool isValid() const { return m_handle != 0; }
    void destroy();

    // Safe from the parallel entity update (writes only this instance's own slot).
    void setTransform(const glm::vec3& pos, const glm::vec3& direction);
    void setPosition(const glm::vec3& pos);
    void setOutput(float output);
    // ACTIVE gate (default on). Off projects no field and gives back the renderer slot; the instance and its parameters
    // are kept. Pass-safe. See Active gate in Docs/Context/Force/CONTEXT.md.
    void setActive(bool active);
    void setReach(float reach);   // total extent: the bubble spans pos .. pos + dir * reach
    void setFocus(float focus);   // shape pinch [0,1]: 0.5 = sphere, 0 = cone at the emitter, 1 = cone at the target
    // Density along the line [0,1] (0 = emitter end, 1 = target end). Output stays the total.
    void setDistribution(float distribution);
    // Lateral scale, reach untouched. 1 = round; below 1 pinches every shape narrower.
    void setWidth(float width);
    void setTeam(uint32 team); // main-thread (rare)
    // Shell opacity [0,1]. 0 skips the shell march only; the field still acts.
    void setShellAlpha(float alpha);
    // Readback source for getAppliedForce / getPressure. Off (default) = CPU pressure bake. On = GPU integral
    // (force_emitter.cs), for emitters that leave the ground band (projectiles).
    void setAnalyticReadback(bool analytic);
    // Bubble light (on by default). Off: this bubble throws no light (it fades over "Bubble light fade"); the field and
    // shell are unchanged.
    void setBubbleLight(bool lit);
    // Merging (on by default). While merged this emitter projects no field of its own; the group's field covers it.
    // Getters keep working.
    void setMergeable(bool mergeable);
    bool getMergeable() const;
    bool isMerged() const; // currently carried by a group emitter
    // Bounding sphere of the bubble this emitter is part of: the group's sphere while merged (groupId is shared by the
    // members), else its own bubble (groupId 0). False = no bubble. Main thread between joinMerge and update().
    bool getBubbleBounds(glm::vec3& center, float& radius, uint32* groupId = nullptr) const;

    // GPU or CPU readback results. Zero until the first readback lands; a few frames old.
    // Force is the opposing field pressure integrated over this bubble; pressure is the mean opposing field strength.
    glm::vec3 getAppliedForce() const;
    float getPressure() const;
    // Estimated current bubble radius under external pressure (iso profile with the threshold raised to max(iso, pressure)).
    // An average, a few frames latent. 0 = no bubble survives.
    float getEquilibriumRadius() const;
    // Field density at the bubble centre per unit of Output (~1.11 for the default sphere). Divide a measured density by
    // this to read it in Output units.
    float getCenterDensityFactor() const;

    // Authored-field getters: live instance state, valid immediately. Return the type's default for an invalid handle.
    float getOutput() const;
    float getReach() const;
    float getFocus() const;
    float getDistribution() const;
    float getWidth() const;
    uint32 getTeam() const;
    float getShellAlpha() const;

private:
    friend class ForceSystem;
    explicit ForceEmitter(uint64 handle) : m_handle(handle) {}
    uint64 m_handle = 0; // instance index | generation << 32; 0 = invalid (generations start at 1)
};
