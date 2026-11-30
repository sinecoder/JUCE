/*
  ==============================================================================

   This file is part of the JUCE framework.
   Copyright (c) Raw Material Software Limited

   JUCE is an open source framework subject to commercial or open source
   licensing.

   By downloading, installing, or using the JUCE framework, or combining the
   JUCE framework with any other source code, object code, content or any other
   copyrightable work, you agree to the terms of the JUCE End User Licence
   Agreement, and all incorporated terms including the JUCE Privacy Policy and
   the JUCE Website Terms of Service, as applicable, which will bind you. If you
   do not agree to the terms of these agreements, we will not license the JUCE
   framework to you, and you must discontinue the installation or download
   process and cease use of the JUCE framework.

   JUCE End User Licence Agreement: https://juce.com/legal/juce-8-licence/
   JUCE Privacy Policy: https://juce.com/juce-privacy-policy
   JUCE Website Terms of Service: https://juce.com/juce-website-terms-of-service/

   Or:

   You may also use this code under the terms of the AGPLv3:
   https://www.gnu.org/licenses/agpl-3.0.en.html

   THE JUCE FRAMEWORK IS PROVIDED "AS IS" WITHOUT ANY WARRANTY, AND ALL
   WARRANTIES, WHETHER EXPRESSED OR IMPLIED, INCLUDING WARRANTY OF
   MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE, ARE DISCLAIMED.

  ==============================================================================
*/

namespace juce
{

class DropShadower::ShadowWindow final : public Component
{
public:
    ShadowWindow (Component* comp, const DropShadow& ds)
        : target (comp), shadow (ds)
    {
        if (comp == nullptr)
        {
            jassertfalse;
            return;
        }

        setVisible (true);
        setAccessible (false);
        setInterceptsMouseClicks (false, false);

        if (comp->isOnDesktop())
        {
           #if JUCE_WINDOWS
            const ScopedThreadDPIAwarenessSetter scope { comp != nullptr ? comp->getWindowHandle() : nullptr };
           #endif

            setSize (1, 1); // to keep the OS happy by not having zero-size windows
            addToDesktop (ComponentPeer::windowIgnoresMouseClicks
                            | ComponentPeer::windowIsTemporary
                            | ComponentPeer::windowIgnoresKeyPresses);

            if (auto* compPeer = comp->getPeer())
                if (auto* selfPeer = getPeer())
                    selfPeer->setCustomPlatformScaleFactor (compPeer->getPlatformScaleFactor());
        }
        else if (Component* const parent = comp->getParentComponent())
        {
            parent->addChildComponent (this);
        }
    }

    void paint (Graphics& g) override
    {
        if (Component* c = target)
            shadow.drawForRectangle (g, getLocalArea (c, c->getLocalBounds()));
    }

    float getDesktopScaleFactor() const override
    {
        if (target != nullptr)
            return target->getDesktopScaleFactor();

        return Component::getDesktopScaleFactor();
    }

private:
    WeakReference<Component> target;
    DropShadow shadow;

    JUCE_DECLARE_NON_COPYABLE (ShadowWindow)
};

class DropShadower::VirtualDesktopWatcher final  : public ComponentListener,
                                                   private Timer
{
public:
    //==============================================================================
    VirtualDesktopWatcher (Component& c) : component (&c)
    {
        component->addComponentListener (this);
        update();
    }

    ~VirtualDesktopWatcher() override
    {
        stopTimer();

        if (auto* c = component.get())
            c->removeComponentListener (this);
    }

    bool shouldHideDropShadow() const
    {
        return hasReasonToHide;
    }

    void addListener (void* listener, std::function<void()> cb)
    {
        listeners[listener] = std::move (cb);
    }

    void removeListener (void* listener)
    {
        listeners.erase (listener);
    }

    //==============================================================================
    void componentParentHierarchyChanged (Component& c) override
    {
        if (component.get() == &c)
        {
            askAtNextUpdate = true;
            update();
        }
    }

    // SineDAW patch (O4: the shadower's polling, SineDAW docs/retirement-plan.md): the
    // polling stops while the window cannot be seen and starts again as it can.
    void componentVisibilityChanged (Component& c) override
    {
        if (component.get() == &c)
            pauseOrResumeIfNeeded();
    }

    void componentMovedOrResized (Component& c, bool, bool) override
    {
        if (component.get() == &c)
            pauseOrResumeIfNeeded();
    }

private:
    //==============================================================================
    // SineDAW patch (O4: the shadower's polling, SineDAW docs/retirement-plan.md): the watcher
    // asked whether its window was on the current virtual desktop five times a second for the
    // window's whole life - a cross-process COM call each time - though a window kept for the
    // session spends most of it hidden: SineDAW's menu window, its small cards and its preset
    // browser stay made, clear (alpha 0) and moved off every screen between uses. The timer
    // now runs only while the window is visible, not minimised and on a display (each change
    // of these comes as a visibility change or a move); a tick of a window still fully
    // transparent asks nothing (it may show in place: the next tick after it does asks), and
    // the first update after the polling starts again always asks, from the message loop
    // rather than inside the move or visibility change that started it. The answer kept while
    // paused is the last one, so the shadows show as they did.
    bool isWorthPolling() const
    {
        auto* c = component.get();

        if (c == nullptr || ! isWindows || ! c->isOnDesktop() || ! c->isShowing())
            return false;

        const auto& displays = Desktop::getInstance().getDisplays().displays;

        if (displays.isEmpty()) // none known: polled, as it was
            return true;

        const auto bounds = c->getScreenBounds();

        for (const auto& display : displays)
            if (display.totalArea.intersects (bounds))
                return true;

        return false;
    }

    void pauseOrResumeIfNeeded()
    {
        const auto worthPolling = isWorthPolling();

        if (worthPolling == isTimerRunning())
            return;

        if (worthPolling)
        {
            askAtNextUpdate = true;
            startTimer (1);
        }
        else
        {
            stopTimer();
        }
    }

    void update()
    {
        bool newHasReasonToHide = false;

        if (! component.wasObjectDeleted() && isWindows && component->isOnDesktop())
        {
            // SineDAW patch (O4): paused, or a clear window's tick - the last answer stands.
            newHasReasonToHide = hasReasonToHide;

            if (isWorthPolling())
            {
                startTimerHz (5);

                if (std::exchange (askAtNextUpdate, false) || component->getAlpha() > 0.0f)
                {
                    WeakReference<VirtualDesktopWatcher> weakThis (this);

                    // During scaling changes this call can trigger a call to HWNDComponentPeer::handleDPIChanging()
                    // which deletes this VirtualDesktopWatcher.
                    newHasReasonToHide = ! detail::WindowingHelpers::isWindowOnCurrentVirtualDesktop (component->getWindowHandle());

                    if (weakThis == nullptr)
                        return;
                }
            }
            else
            {
                stopTimer();
                askAtNextUpdate = true;
            }
        }
        else
        {
            stopTimer();
        }

        if (std::exchange (hasReasonToHide, newHasReasonToHide) != newHasReasonToHide)
            for (auto& l : listeners)
                l.second();
    }

    void timerCallback() override
    {
        update();
    }

    //==============================================================================
    WeakReference<Component> component;
    const bool isWindows = (SystemStats::getOperatingSystemType() & SystemStats::Windows) != 0;
    bool hasReasonToHide = false;
    bool askAtNextUpdate = true; // SineDAW patch (O4): the next update asks, whatever the window's alpha
    std::map<void*, std::function<void()>> listeners;

    JUCE_DECLARE_WEAK_REFERENCEABLE (VirtualDesktopWatcher)
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VirtualDesktopWatcher)
};

class DropShadower::ParentVisibilityChangedListener final : public ComponentListener
{
public:
    ParentVisibilityChangedListener (Component& r, ComponentListener& l)
        : root (&r), listener (&l)
    {
        updateParentHierarchy();
    }

    ~ParentVisibilityChangedListener() override
    {
        for (auto& compEntry : observedComponents)
            if (auto* comp = compEntry.get())
                comp->removeComponentListener (this);
    }

    void componentVisibilityChanged (Component& component) override
    {
        if (root != &component)
            listener->componentVisibilityChanged (*root);
    }

    void componentParentHierarchyChanged (Component& component) override
    {
        if (root == &component)
            updateParentHierarchy();
    }

private:
    class ComponentWithWeakReference
    {
    public:
        explicit ComponentWithWeakReference (Component& c)
            : ptr (&c), ref (&c) {}

        Component* get() const { return ref.get(); }

        bool operator< (const ComponentWithWeakReference& other) const { return ptr < other.ptr; }

    private:
        Component* ptr;
        WeakReference<Component> ref;
    };

    void updateParentHierarchy()
    {
        const auto lastSeenComponents = std::exchange (observedComponents, std::invoke ([&]
        {
            std::set<ComponentWithWeakReference> result;

            for (auto node = root; node != nullptr; node = node->getParentComponent())
                result.emplace (*node);

            return result;
        }));

        const auto withDifference = [] (const auto& rangeA, const auto& rangeB, auto&& callback)
        {
            std::vector<ComponentWithWeakReference> result;
            std::set_difference (rangeA.begin(), rangeA.end(), rangeB.begin(), rangeB.end(), std::back_inserter (result));

            for (const auto& item : result)
                if (auto* c = item.get())
                    callback (*c);
        };

        withDifference (lastSeenComponents, observedComponents, [this] (auto& comp) { comp.removeComponentListener (this); });
        withDifference (observedComponents, lastSeenComponents, [this] (auto& comp) { comp.addComponentListener (this); });
    }

    Component* root = nullptr;
    ComponentListener* listener = nullptr;
    std::set<ComponentWithWeakReference> observedComponents;

    JUCE_DECLARE_NON_COPYABLE (ParentVisibilityChangedListener)
    JUCE_DECLARE_NON_MOVEABLE (ParentVisibilityChangedListener)
};

class DropShadower::ScaleWatcher
{
public:
    explicit ScaleWatcher (DropShadower& shadower)
    {
        if (shadower.owner == nullptr)
            return;

        notifier.emplace (shadower.owner.get(), [&shadower] (auto x)
        {
            for (auto sw : shadower.shadowWindows)
            {
                if (! sw->isOnDesktop())
                    continue;

                if (auto* peer = sw->getPeer())
                    peer->setCustomPlatformScaleFactor (x);
            }

            shadower.updateShadows();
        });
    }

private:
    std::optional<NativeScaleFactorNotifier> notifier;
};

//==============================================================================
DropShadower::DropShadower (const DropShadow& ds)  : shadow (ds)  {}

DropShadower::~DropShadower()
{
    if (virtualDesktopWatcher != nullptr)
        virtualDesktopWatcher->removeListener (this);

    if (owner != nullptr)
    {
        owner->removeComponentListener (this);
        owner = nullptr;
    }

    updateParent();

    const ScopedValueSetter<bool> setter (reentrant, true);
    shadowWindows.clear();
}

void DropShadower::setOwner (Component* componentToFollow)
{
    if (componentToFollow != owner)
    {
        if (owner != nullptr)
            owner->removeComponentListener (this);

        // (the component can't be null)
        jassert (componentToFollow != nullptr);

        owner = componentToFollow;
        jassert (owner != nullptr);

        updateParent();
        owner->addComponentListener (this);

        // The visibility of `owner` is transitively affected by the visibility of its parents. Thus we need to trigger the
        // componentVisibilityChanged() event in case it changes for any of the parents.
        visibilityChangedListener = std::make_unique<ParentVisibilityChangedListener> (*owner,
                                                                                       static_cast<ComponentListener&> (*this));

        virtualDesktopWatcher = std::make_unique<VirtualDesktopWatcher> (*owner);
        virtualDesktopWatcher->addListener (this, [this] { updateShadows(); });

        scaleWatcher = std::make_unique<ScaleWatcher> (*this);

        updateShadows();
    }
}

void DropShadower::updateParent()
{
    if (Component* p = lastParentComp)
        p->removeComponentListener (this);

    lastParentComp = owner != nullptr ? owner->getParentComponent() : nullptr;

    if (Component* p = lastParentComp)
        p->addComponentListener (this);
}

void DropShadower::componentMovedOrResized (Component& c, bool /*wasMoved*/, bool /*wasResized*/)
{
    if (owner == &c)
        updateShadows();
}

void DropShadower::componentBroughtToFront (Component& c)
{
    if (owner == &c)
        updateShadows();
}

void DropShadower::componentChildrenChanged (Component&)
{
    updateShadows();
}

void DropShadower::componentParentHierarchyChanged (Component& c)
{
    if (owner == &c)
    {
        updateParent();
        updateShadows();
    }
}

void DropShadower::componentVisibilityChanged (Component& c)
{
    if (owner == &c)
        updateShadows();
}

void DropShadower::updateShadows()
{
    if (reentrant)
        return;

    const ScopedValueSetter<bool> setter (reentrant, true);

    if (owner != nullptr
        && owner->isShowing()
        && owner->getWidth() > 0 && owner->getHeight() > 0
        && (Desktop::canUseSemiTransparentWindows() || owner->getParentComponent() != nullptr)
        && (virtualDesktopWatcher == nullptr || ! virtualDesktopWatcher->shouldHideDropShadow()))
    {
        while (shadowWindows.size() < 4)
            shadowWindows.add (new ShadowWindow (owner, shadow));

        const auto shadowEdge = jmax (shadow.offset.x, shadow.offset.y) + shadow.radius;
        const auto w = owner->getWidth();
        const auto h = owner->getHeight();

        for (int i = 4; --i >= 0;)
        {
            // there seem to be rare situations where the dropshadower may be deleted by
            // callbacks during this loop, so use a weak ref to watch out for this
            const WeakReference sw (shadowWindows[i]);

            if (sw != nullptr)
            {
                sw->setAlwaysOnTop (owner->isAlwaysOnTop());

                if (sw == nullptr)
                    return;

                const auto shadowBounds = std::invoke ([&]
                {
                    switch (i)
                    {
                        case 0: return Rectangle { shadowEdge, h + shadowEdge + shadowEdge }.withPosition ({ -shadowEdge, -shadowEdge });
                        case 1: return Rectangle { shadowEdge, h + shadowEdge + shadowEdge }.withPosition ({ w, -shadowEdge });
                        case 2: return Rectangle { w, shadowEdge }.withPosition ({ 0, -shadowEdge });
                        case 3: return Rectangle { w, shadowEdge }.withPosition ({ 0, h });
                        default: break;
                    }

                    return Rectangle<int>{};
                });

                {
                    using Scope = decltype (std::declval<ComponentPeer>().setMultimonitorPositionOverride ({}));
                    const auto scope = std::invoke ([&]() -> std::optional<Scope>
                    {
                        auto* peer = owner->isOnDesktop() ? owner->getPeer() : nullptr;

                        if (peer == nullptr)
                            return std::nullopt;

                        auto* shadowPeer = sw->getPeer();

                        if (shadowPeer == nullptr)
                            return std::nullopt;

                        using SH = detail::ScalingHelpers;
                        const auto localPos = SH::scaledScreenPosToUnscaled (*owner, shadowBounds.getPosition().toFloat());
                        const auto multimonitorPos = peer->localToMultimonitor (localPos);

                        return shadowPeer->setMultimonitorPositionOverride (multimonitorPos.roundToInt());
                    });

                    sw->setBounds (shadowBounds + owner->getPosition());
                }

                if (sw == nullptr)
                    return;

                sw->toBehind (i == 3 ? owner.get() : shadowWindows.getUnchecked (i + 1));
            }
        }
    }
    else
    {
        shadowWindows.clear();
    }
}

} // namespace juce
