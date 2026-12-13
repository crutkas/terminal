/*++
Copyright (c) Microsoft Corporation
Licensed under the MIT license.

Module Name:
- ActionsViewModel.h

Abstract:
- This contains the view models for everything related to the Actions pages (Actions.xaml and EditAction.xaml)
- ActionsViewModel:
    - Contains the "current page" enum, which dictates whether we're in the top-level Actions page or the EditAction page
    - Contains the full command list, and keeps track of the "current command" that is being edited
        - These are in the form of CommandViewModel(s)
    - Handles modification to the list of commands, i.e. addition/deletion
    - Listens to each CommandViewModel for key chord events for addition/modification/deletion of keychords
- CommandViewModel:
    - Constructed with a Model::Command object
    - View model for each specific command item
    - Contains higher-level detail about the command itself such as name, whether it is a user command, and the shortcut action type
    - Contains an ActionArgsViewModel, which it creates according to the shortcut action type
        - Recreates the ActionArgsViewModel whenever the shortcut action type changes
    - Contains the full keybinding list, in the form of KeyChordViewModel(s)
- ActionArgsViewModel:
    - Constructed with a Model::ActionAndArgs object
    - Contains a vector of ArgWrapper(s), one ArgWrapper for each arg
    - Listens and propagates changes to the ArgWrappers
- ArgWrapper:
    - Wrapper for each argument
    - Handles binding and bind back logic for the presentation and modification of the argument via the UI
        - Has separate binding and bind back logic depending on the type of the argument
- KeyChordViewModel:
    - Constructed with a Control::KeyChord object
    - Handles binding and bind back logic for the presentation and modification of a keybinding via the UI

--*/

#pragma once

#include "ActionsViewModel.g.h"
#include "CommandViewModel.g.h"
#include "ArgWrapper.g.h"
#include "ActionArgsViewModel.g.h"
#include "KeyChordViewModel.g.h"
#include "ModifyKeyChordEventArgs.g.h"
#include "Utils.h"
#include "ViewModelHelpers.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct ModifyKeyChordEventArgs : ModifyKeyChordEventArgsT<ModifyKeyChordEventArgs>
    {
    public:
        ModifyKeyChordEventArgs(const Control::KeyChord& oldKeys, const Control::KeyChord& newKeys) :
            _OldKeys{ oldKeys },
            _NewKeys{ newKeys } {}

        WINRT_PROPERTY(Control::KeyChord, OldKeys, nullptr);
        WINRT_PROPERTY(Control::KeyChord, NewKeys, nullptr);
    };

    struct CommandViewModel : CommandViewModelT<CommandViewModel>, ViewModelHelper<CommandViewModel>
    {
    public:
        CommandViewModel(const winrt::Microsoft::Terminal::Settings::Model::Command& cmd,
                         std::vector<Control::KeyChord> keyChordList,
                         const Editor::ActionsViewModel& actionsPageVM,
                         winrt::Windows::Foundation::Collections::IMap<Model::ShortcutAction, winrt::hstring> availableActionsAndNamesMap,
                         winrt::Windows::Foundation::Collections::IMap<winrt::hstring, Model::ShortcutAction> nameToActionMap);
        void Initialize();

        winrt::hstring DisplayName();
        winrt::hstring Name() const noexcept;
        void Name(const winrt::hstring& newName);
        winrt::hstring DisplayNameAndKeyChordAutomationPropName();

        winrt::hstring FirstKeyChordText() const;
        Control::KeyChord FirstKeyChord() const noexcept;
        bool HasNoKeyChords() const noexcept;
        Microsoft::UI::Xaml::VerticalAlignment NameVerticalAlignment() const noexcept;
        bool HasNoKeySequences() const noexcept;
        winrt::hstring ID() const noexcept;
        bool IsUserAction() const noexcept;

        void Edit_Click();
        til::typed_event<Editor::CommandViewModel, IInspectable> EditRequested;

        void Delete_Click();
        til::typed_event<Editor::CommandViewModel, IInspectable> DeleteRequested;
        Model::Command& _CommittedCommand();
        void AddKeybinding_Click();
        static winrt::hstring _KeyChordCommandID(const winrt::weak_ref<CommandViewModel>& weakThis, const winrt::hstring& id);
        void CancelPendingKeyChordEdit();
        void RemoveMatchingKeyChord(const Control::KeyChord& keys, const Editor::KeyChordViewModel& exclude);
        void _LeaveEditor(const Editor::ActionsViewModel& actionsPageVM);
        // UIA text
        winrt::hstring ActionNameTextBoxAutomationPropName() const;
        winrt::hstring ShortcutActionComboBoxAutomationPropName() const;

        til::typed_event<IInspectable, Editor::ArgWrapper> PropagateColorSchemeRequested;
        til::typed_event<IInspectable, Editor::ArgWrapper> PropagateColorSchemeNamesRequested;
        til::typed_event<IInspectable, Editor::ArgWrapper> PropagateWindowRootRequested;
        til::typed_event<IInspectable, IInspectable> FocusContainer;

        VIEW_MODEL_OBSERVABLE_PROPERTY(IInspectable, ProposedShortcutActionName);
        VIEW_MODEL_OBSERVABLE_PROPERTY(Editor::ActionArgsViewModel, ActionArgsVM, nullptr);
        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<hstring>, AvailableShortcutActions, nullptr);
        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<Editor::KeyChordViewModel>, KeyChordList, nullptr);
        WINRT_PROPERTY(bool, IsNewCommand, false);
        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<Editor::KeySequenceViewModel>, KeySequenceList, nullptr);
    private:
        winrt::hstring _cachedDisplayName;
        winrt::Microsoft::Terminal::Settings::Model::Command _command;
        std::vector<Control::KeyChord> _keyChordList;
        weak_ref<Editor::ActionsViewModel> _actionsPageVM{ nullptr };
        winrt::Windows::Foundation::Collections::IMap<Model::ShortcutAction, winrt::hstring> _availableActionsAndNamesMap;
        winrt::Windows::Foundation::Collections::IMap<winrt::hstring, Model::ShortcutAction> _nameToActionMap;
        void _RegisterKeyChordVMEvents(Editor::KeyChordViewModel kcVM);
        void _RegisterActionArgsVMEvents(Editor::ActionArgsViewModel actionArgsVM);
        void _ReplaceCommandWithUserCopy(bool reinitialize);
        void _CreateAndInitializeActionArgsVMHelper();
        void _ReindexKeyChordList();
    };

    struct ArgWrapper : ArgWrapperT<ArgWrapper>, ViewModelHelper<ArgWrapper>
    {
    public:
        ArgWrapper(const Model::ArgDescriptor& descriptor, const winrt::Windows::Foundation::IInspectable& value);
        void Initialize();

        winrt::hstring Name() const noexcept { return _descriptor.Name; };
        winrt::hstring Type() const noexcept { return _descriptor.Type; };
        Model::ArgTypeHint TypeHint() const noexcept { return _descriptor.TypeHint; };
        bool Required() const noexcept { return _descriptor.Required; };
        Editor::IHostedInWindow WindowRoot() const noexcept { return _WeakWindowRoot.get(); }
        void WindowRoot(const Editor::IHostedInWindow& value) { _WeakWindowRoot = value; }

        // We cannot use the macro here because we need to implement additional logic for the setter
        winrt::Windows::Foundation::IInspectable EnumValue() const noexcept { return _EnumValue; };
        void EnumValue(const winrt::Windows::Foundation::IInspectable& value);
        winrt::Windows::Foundation::Collections::IObservableVector<Microsoft::Terminal::Settings::Editor::EnumEntry> EnumList() const noexcept { return _EnumList; };
        winrt::Windows::Foundation::Collections::IObservableVector<Microsoft::Terminal::Settings::Editor::FlagEntry> FlagList() const noexcept { return _FlagList; };

        // unboxing functions
        winrt::hstring UnboxString(const winrt::Windows::Foundation::IInspectable& value);
        int32_t UnboxInt32(const winrt::Windows::Foundation::IInspectable& value);
        float UnboxInt32Optional(const winrt::Windows::Foundation::IInspectable& value);
        uint32_t UnboxUInt32(const winrt::Windows::Foundation::IInspectable& value);
        float UnboxUInt32Optional(const winrt::Windows::Foundation::IInspectable& value);
        float UnboxFloat(const winrt::Windows::Foundation::IInspectable& value);
        bool UnboxBool(const winrt::Windows::Foundation::IInspectable& value);
        winrt::Windows::Foundation::IReference<bool> UnboxBoolOptional(const winrt::Windows::Foundation::IInspectable& value);
        winrt::Windows::Foundation::IReference<Microsoft::Terminal::Core::Color> UnboxTerminalCoreColorOptional(const winrt::Windows::Foundation::IInspectable& value);
        winrt::Windows::Foundation::IReference<Microsoft::Terminal::Core::Color> UnboxWindowsUIColorOptional(const winrt::Windows::Foundation::IInspectable& value);

        // bind back functions
        void StringBindBack(const winrt::hstring& newValue);
        void Int32BindBack(const double newValue);
        void Int32OptionalBindBack(const double newValue);
        void UInt32BindBack(const double newValue);
        void UInt32OptionalBindBack(const double newValue);
        void FloatBindBack(const double newValue);
        void BoolBindBack(bool newValue);
        void BoolOptionalBindBack(const winrt::Windows::Foundation::IReference<bool> newValue);
        void TerminalCoreColorBindBack(const winrt::Windows::Foundation::IReference<Microsoft::Terminal::Core::Color> newValue);
        void WindowsUIColorBindBack(const winrt::Windows::Foundation::IReference<Microsoft::Terminal::Core::Color> newValue);

        safe_void_coroutine BrowseForFile_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& e);
        safe_void_coroutine BrowseForFolder_Click(const winrt::Windows::Foundation::IInspectable& sender, const Microsoft::UI::Xaml::RoutedEventArgs& e);

        // some argWrappers need to know additional information (like the default color scheme or the list of all color scheme names)
        // to avoid populating all ArgWrappers with that information, instead we emit an event when we need that information
        // (these events then get propagated up to the ActionsVM) and then the actionsVM will populate the value in us
        // since there's an actionArgsVM above us and a commandVM above that, the event does get propagated through a few times but that's
        // probably better than having every argWrapper contain the information by default
        til::typed_event<IInspectable, Editor::ArgWrapper> ColorSchemeRequested;
        til::typed_event<IInspectable, Editor::ArgWrapper> ColorSchemeNamesRequested;
        til::typed_event<IInspectable, Editor::ArgWrapper> WindowRootRequested;

        VIEW_MODEL_OBSERVABLE_PROPERTY(Editor::ColorSchemeViewModel, DefaultColorScheme, nullptr);
        VIEW_MODEL_OBSERVABLE_PROPERTY(winrt::Windows::Foundation::IInspectable, Value, nullptr);
        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IVector<winrt::hstring>, ColorSchemeNamesList, nullptr);

    private:
        Model::ArgDescriptor _descriptor;
        winrt::weak_ref<Editor::IHostedInWindow> _WeakWindowRoot{ nullptr };
        winrt::Windows::Foundation::IInspectable _EnumValue{ nullptr };
        winrt::Windows::Foundation::Collections::IObservableVector<Microsoft::Terminal::Settings::Editor::EnumEntry> _EnumList;
        winrt::Windows::Foundation::Collections::IObservableVector<Microsoft::Terminal::Settings::Editor::FlagEntry> _FlagList;
        bool _TryInitializeTabsPosition();
        template<typename EnumType>
        void _InitializeEnumListAndValue(
            const winrt::Windows::Foundation::Collections::IMapView<winrt::hstring, EnumType>& mappings,
            const winrt::hstring& resourceSectionAndType,
            const winrt::hstring& resourceProperty,
            const bool nullable);

        template<typename EnumType>
        void _InitializeFlagListAndValue(
            const winrt::Windows::Foundation::Collections::IMapView<winrt::hstring, EnumType>& mappings,
            const winrt::hstring& resourceSectionAndType,
            const winrt::hstring& resourceProperty,
            const bool nullable);
    };

    struct ActionArgsViewModel : ActionArgsViewModelT<ActionArgsViewModel>, ViewModelHelper<ActionArgsViewModel>
    {
    public:
        ActionArgsViewModel(const Microsoft::Terminal::Settings::Model::ActionAndArgs actionAndArgs);
        void Initialize();

        bool HasArgs() const noexcept;
        void ReplaceActionAndArgs(Model::ActionAndArgs newActionAndArgs);

        til::typed_event<IInspectable, IInspectable> WrapperValueChanged;
        til::typed_event<IInspectable, Editor::ArgWrapper> PropagateColorSchemeRequested;
        til::typed_event<IInspectable, Editor::ArgWrapper> PropagateColorSchemeNamesRequested;
        til::typed_event<IInspectable, Editor::ArgWrapper> PropagateWindowRootRequested;

        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<Editor::ArgWrapper>, ArgValues, nullptr);

    private:
        Model::ActionAndArgs _actionAndArgs{ nullptr };
    };

    struct KeyChordViewModel : KeyChordViewModelT<KeyChordViewModel>, ViewModelHelper<KeyChordViewModel>
    {
    public:
        KeyChordViewModel(Control::KeyChord CurrentKeys);

        void CurrentKeys(const Control::KeyChord& newKeys);
        Control::KeyChord CurrentKeys() const noexcept;

        void ToggleEditMode();
        void AcceptChanges();
        void CancelChanges();
        void DeleteKeyChord();

        winrt::hstring DisplayLabel() const;

        // UIA Text
        hstring CancelButtonName() const noexcept;
        hstring AcceptButtonName() const noexcept;
        hstring DeleteButtonName() const noexcept;
        hstring EditButtonName() const;

        VIEW_MODEL_OBSERVABLE_PROPERTY(bool, IsInEditMode, false);
        VIEW_MODEL_OBSERVABLE_PROPERTY(Control::KeyChord, ProposedKeys);
        VIEW_MODEL_OBSERVABLE_PROPERTY(winrt::hstring, KeyChordText);
        VIEW_MODEL_OBSERVABLE_PROPERTY(Microsoft::UI::Xaml::Controls::Flyout, AcceptChangesFlyout, nullptr);
        VIEW_MODEL_OBSERVABLE_PROPERTY(int32_t, Index, 0);

    public:
        til::typed_event<Editor::KeyChordViewModel, Terminal::Control::KeyChord> AddKeyChordRequested;
        til::typed_event<Editor::KeyChordViewModel, Editor::ModifyKeyChordEventArgs> ModifyKeyChordRequested;
        til::typed_event<Editor::KeyChordViewModel, Terminal::Control::KeyChord> DeleteKeyChordRequested;

    private:
        Control::KeyChord _currentKeys;
    };

    struct ActionsViewModel : ActionsViewModelT<ActionsViewModel>, ViewModelHelper<ActionsViewModel>
    {
    public:
        ActionsViewModel(Model::CascadiaSettings settings);
        void UpdateSettings(const Model::CascadiaSettings& settings);
        void MarkAsVisited();
        bool DisplayBadge() const noexcept;

        void AddNewCommand();
        void ReSortCommandList();

        void CurrentCommand(const Editor::CommandViewModel& newCommand);
        Editor::CommandViewModel CurrentCommand();
        void CmdListItemClicked(const winrt::Windows::Foundation::IInspectable& sender, const winrt::Microsoft::UI::Xaml::Controls::ItemClickEventArgs& e);

        void DeleteKeyChord(const Control::KeyChord& keys);
        void AttemptAddOrModifyKeyChord(const Editor::KeyChordViewModel& senderVM, winrt::hstring commandID, const Control::KeyChord& newKeys, const Control::KeyChord& oldKeys);
        void AddCopiedCommand(const Model::Command& newCommand);
        void RegenerateCommandID(const Model::Command& command);
        winrt::hstring _CommitCurrentCommand();
        Editor::KeyChordViewModel FindKeyChordEditInProgress(const Editor::KeyChordViewModel& exclude) const;
        void CancelPendingKeyChordEdit();

        winrt::Windows::Foundation::Collections::IMap<Model::ShortcutAction, winrt::hstring> AvailableShortcutActionsAndNames();
        winrt::Windows::Foundation::Collections::IMap<winrt::hstring, Model::ShortcutAction> NameToActionMap();

        til::typed_event<Editor::CommandViewModel, Editor::KeyChordViewModel> FocusKeyChordContainerRequested;

        WINRT_PROPERTY(winrt::Windows::Foundation::Collections::IObservableVector<Editor::CommandViewModel>, CommandList);
        WINRT_OBSERVABLE_PROPERTY(ActionsSubPage, CurrentPage, _propertyChangedHandlers, ActionsSubPage::Base);

    private:
        Editor::CommandViewModel _CurrentCommand{ nullptr };
        Model::CascadiaSettings _Settings;
        winrt::Windows::Foundation::Collections::IMap<Model::ShortcutAction, winrt::hstring> _AvailableActionsAndNamesMap;
        winrt::Windows::Foundation::Collections::IMap<winrt::hstring, Model::ShortcutAction> _NameToActionMap;
        bool _CommandListDirty{ false };

        void _MakeCommandVMsHelper();
        void _RegisterCmdVMEvents(com_ptr<implementation::CommandViewModel>& cmdVM);
        void _RemoveStaleKeyChordVMs(const Control::KeyChord& keys, const Editor::KeyChordViewModel& exclude);

        void _CmdVMEditRequestedHandler(const Editor::CommandViewModel& senderVM, const IInspectable& args);
        void _CmdVMDeleteRequestedHandler(const Editor::CommandViewModel& senderVM, const IInspectable& args);
        void _CmdVMPropagateColorSchemeRequestedHandler(const IInspectable& sender, const Editor::ArgWrapper& wrapper);
        void _CmdVMPropagateColorSchemeNamesRequestedHandler(const IInspectable& sender, const Editor::ArgWrapper& wrapper);
    };
}

namespace winrt::Microsoft::Terminal::Settings::Editor::factory_implementation
{
    BASIC_FACTORY(ActionsViewModel);
}

#include "KeySequenceViewModel.g.h"
#include "KeySequenceChord.g.h"

namespace winrt::Microsoft::Terminal::Settings::Editor::implementation
{
    struct KeySequenceChord : KeySequenceChordT<KeySequenceChord>
    {
        KeySequenceChord(const Control::KeyChord& chord, const winrt::hstring& separator) :
            _chord{ chord }, _separator{ separator } {}
        Control::KeyChord Chord() const noexcept { return _chord; }
        winrt::hstring Separator() const noexcept { return _separator; }

    private:
        Control::KeyChord _chord;
        winrt::hstring _separator;
    };
    // A key sequence ("ctrl+b x") that runs a command. The settings UI only lists them; they're changed in settings.json.
    struct KeySequenceViewModel : KeySequenceViewModelT<KeySequenceViewModel>
    {
        explicit KeySequenceViewModel(const winrt::Windows::Foundation::Collections::IVector<Control::KeyChord>& chords);

        winrt::Windows::Foundation::Collections::IObservableVector<Editor::KeySequenceChord> Chords() const noexcept { return _chords; }
        winrt::hstring Text() const noexcept { return _text; }
        winrt::hstring DisplayLabel() const;
        winrt::hstring AutomationName() const noexcept { return _automationName; }
        winrt::hstring ReadOnlyHelpText() const;

        // The command's key sequences, or nullptr if it has none (so the UI doesn't hold empty lists).
        static winrt::Windows::Foundation::Collections::IObservableVector<Editor::KeySequenceViewModel> ForCommand(const Model::IActionMapView& actionMap, const winrt::hstring& cmdID);
        // Appends ", <sequence>" for each one to a command's narrator name.
        static winrt::hstring AppendToAutomationName(const winrt::hstring& name, const winrt::Windows::Foundation::Collections::IObservableVector<Editor::KeySequenceViewModel>& sequences);

    private:
        winrt::Windows::Foundation::Collections::IObservableVector<Editor::KeySequenceChord> _chords;
        winrt::hstring _text;
        winrt::hstring _automationName;
    };
}
