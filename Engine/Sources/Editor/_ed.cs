using System;
using System.Collections;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Threading.Tasks;
using System.Windows.Input;
using Avalonia;
using Avalonia.Animation;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Presenters;
using Avalonia.Controls.Primitives;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Markup.Xaml.Templates;
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Nodify.Avalonia.Connections;
using Nodify.Avalonia.EditorStates;
using Nodify.Avalonia.Events;
using Nodify.Avalonia.Extensions;
using Nodify.Avalonia.Helpers;

namespace Nodify.Avalonia;

[TemplatePart(Name = "PART_ItemsHostPresenter", Type = typeof(ItemsPresenter))]
[DefaultProperty("Decorators")]
public class NodifyEditor : SelectingItemsControl, IRoutedCommandBindable
{
	public static readonly StyledProperty<double> ViewportZoomProperty;

	public static readonly StyledProperty<double> MinViewportZoomProperty;

	public static readonly StyledProperty<double> MaxViewportZoomProperty;

	public static readonly StyledProperty<Point> ViewportLocationProperty;

	public static readonly StyledProperty<Size> ViewportSizeProperty;

	public static readonly StyledProperty<Rect> ItemsExtentProperty;

	public static readonly StyledProperty<Rect> DecoratorsExtentProperty;

	public static readonly DirectProperty<NodifyEditor, TransformGroup> ViewportTransformProperty;

	public static readonly RoutedEvent ViewportUpdatedEvent;

	protected readonly TranslateTransform TranslateTransform = new TranslateTransform();

	protected readonly ScaleTransform ScaleTransform = new ScaleTransform();

	public static readonly StyledProperty<double> BringIntoViewSpeedProperty;

	public static readonly StyledProperty<double> BringIntoViewMaxDurationProperty;

	public static readonly StyledProperty<bool> DisplayConnectionsOnTopProperty;

	public static readonly StyledProperty<bool> DisableAutoPanningProperty;

	public static readonly StyledProperty<double> AutoPanSpeedProperty;

	public static readonly StyledProperty<double> AutoPanEdgeDistanceProperty;

	public static readonly StyledProperty<DataTemplate> ConnectionTemplateProperty;

	public static readonly StyledProperty<DataTemplate> DecoratorTemplateProperty;

	public static readonly StyledProperty<DataTemplate> PendingConnectionTemplateProperty;

	public static readonly StyledProperty<ControlTheme> SelectionRectangleThemeProperty;

	public static readonly StyledProperty<ControlTheme> DecoratorContainerThemeProperty;

	public static readonly DirectProperty<NodifyEditor, Rect> SelectedAreaProperty;

	public static readonly DirectProperty<NodifyEditor, bool> IsSelectingProperty;

	public static readonly DirectProperty<NodifyEditor, bool> IsPanningProperty;

	public static readonly DirectProperty<NodifyEditor, Point> MouseLocationProperty;

	public static readonly StyledProperty<IEnumerable> ConnectionsProperty;

	public new static readonly DirectProperty<SelectingItemsControl, IList?> SelectedItemsProperty;

	public static readonly StyledProperty<object> PendingConnectionProperty;

	public static readonly StyledProperty<uint> GridCellSizeProperty;

	public static readonly StyledProperty<bool> DisableZoomingProperty;

	public static readonly StyledProperty<bool> DisablePanningProperty;

	public static readonly StyledProperty<bool> EnableRealtimeSelectionProperty;

	public static readonly StyledProperty<IEnumerable> DecoratorsProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> ConnectionCompletedCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> ConnectionStartedCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> DisconnectConnectorCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> RemoveConnectionCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> ItemsDragStartedCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> ItemsDragCompletedCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> ItemsSelectStartedCommandProperty;

	public static readonly DirectProperty<NodifyEditor, ICommand?> ItemsSelectCompletedCommandProperty;

	private IDraggingStrategy? _draggingStrategy;

	private DispatcherTimer? _autoPanningTimer;

	private bool _isPointerCaptureWithin;

	private readonly Stack<EditorState> _states = new Stack<EditorState>();

	private bool _isSelecting;

	private Rect _selectedArea;

	private Point _mouseLocation;

	private ICommand _connectionCompletedCommand;

	private ICommand _connectionStartedCommand;

	private ICommand _itemsSelectCompletedCommand;

	private ICommand _removeConnectionCommand;

	private ICommand _disconnectConnectorCommand;

	private ICommand _itemsDragStartedCommand;

	private ICommand _itemsDragCompletedCommand;

	private ICommand _itemsSelectStartedCommand;

	private bool _isPanning;

	private TransformGroup _viewportTransform = new TransformGroup();

	public TransformGroup ViewportTransform => _viewportTransform;

	public Size ViewportSize
	{
		get
		{
			return GetValue(ViewportSizeProperty);
		}
		set
		{
			SetValue(ViewportSizeProperty, value);
		}
	}

	public Point ViewportLocation
	{
		get
		{
			return GetValue(ViewportLocationProperty);
		}
		set
		{
			SetValue(ViewportLocationProperty, value);
		}
	}

	public double ViewportZoom
	{
		get
		{
			return GetValue(ViewportZoomProperty);
		}
		set
		{
			SetValue(ViewportZoomProperty, value);
		}
	}

	public double MinViewportZoom
	{
		get
		{
			return GetValue(MinViewportZoomProperty);
		}
		set
		{
			SetValue(MinViewportZoomProperty, value);
		}
	}

	public double MaxViewportZoom
	{
		get
		{
			return GetValue(MaxViewportZoomProperty);
		}
		set
		{
			SetValue(MaxViewportZoomProperty, value);
		}
	}

	public Rect ItemsExtent
	{
		get
		{
			return GetValue(ItemsExtentProperty);
		}
		set
		{
			SetValue(ItemsExtentProperty, value);
		}
	}

	public Rect DecoratorsExtent
	{
		get
		{
			return GetValue(DecoratorsExtentProperty);
		}
		set
		{
			SetValue(DecoratorsExtentProperty, value);
		}
	}

	public double BringIntoViewMaxDuration
	{
		get
		{
			return GetValue(BringIntoViewMaxDurationProperty);
		}
		set
		{
			SetValue(BringIntoViewMaxDurationProperty, value);
		}
	}

	public double BringIntoViewSpeed
	{
		get
		{
			return GetValue(BringIntoViewSpeedProperty);
		}
		set
		{
			SetValue(BringIntoViewSpeedProperty, value);
		}
	}

	public bool DisplayConnectionsOnTop
	{
		get
		{
			return GetValue(DisplayConnectionsOnTopProperty);
		}
		set
		{
			SetValue(DisplayConnectionsOnTopProperty, value);
		}
	}

	public bool DisableAutoPanning
	{
		get
		{
			return GetValue(DisableAutoPanningProperty);
		}
		set
		{
			SetValue(DisableAutoPanningProperty, value);
		}
	}

	public double AutoPanSpeed
	{
		get
		{
			return GetValue(AutoPanSpeedProperty);
		}
		set
		{
			SetValue(AutoPanSpeedProperty, value);
		}
	}

	public double AutoPanEdgeDistance
	{
		get
		{
			return GetValue(AutoPanEdgeDistanceProperty);
		}
		set
		{
			SetValue(AutoPanEdgeDistanceProperty, value);
		}
	}

	public DataTemplate ConnectionTemplate
	{
		get
		{
			return GetValue(ConnectionTemplateProperty);
		}
		set
		{
			SetValue(ConnectionTemplateProperty, value);
		}
	}

	public DataTemplate DecoratorTemplate
	{
		get
		{
			return GetValue(DecoratorTemplateProperty);
		}
		set
		{
			SetValue(DecoratorTemplateProperty, value);
		}
	}

	public DataTemplate PendingConnectionTemplate
	{
		get
		{
			return GetValue(PendingConnectionTemplateProperty);
		}
		set
		{
			SetValue(PendingConnectionTemplateProperty, value);
		}
	}

	public ControlTheme SelectionRectangleTheme
	{
		get
		{
			return GetValue(SelectionRectangleThemeProperty);
		}
		set
		{
			SetValue(SelectionRectangleThemeProperty, value);
		}
	}

	public ControlTheme DecoratorContainerTheme
	{
		get
		{
			return GetValue(DecoratorContainerThemeProperty);
		}
		set
		{
			SetValue(DecoratorContainerThemeProperty, value);
		}
	}

	public Rect SelectedArea
	{
		get
		{
			return _selectedArea;
		}
		internal set
		{
			SetAndRaise(SelectedAreaProperty, ref _selectedArea, value);
		}
	}

	public bool IsSelecting
	{
		get
		{
			return _isSelecting;
		}
		internal set
		{
			if (SetAndRaise(IsSelectingProperty, ref _isSelecting, value))
			{
				OnIsSelectingChanged(value);
			}
		}
	}

	public bool IsPanning
	{
		get
		{
			return _isPanning;
		}
		protected internal set
		{
			SetAndRaise(IsPanningProperty, ref _isPanning, value);
		}
	}

	public Point MouseLocation
	{
		get
		{
			return _mouseLocation;
		}
		protected set
		{
			SetAndRaise(MouseLocationProperty, ref _mouseLocation, value);
		}
	}

	public IEnumerable Decorators
	{
		get
		{
			return GetValue(DecoratorsProperty);
		}
		set
		{
			SetValue(DecoratorsProperty, value);
		}
	}

	public uint GridCellSize
	{
		get
		{
			return GetValue(GridCellSizeProperty);
		}
		set
		{
			SetValue(GridCellSizeProperty, value);
		}
	}

	public IEnumerable Connections
	{
		get
		{
			return GetValue(ConnectionsProperty);
		}
		set
		{
			SetValue(ConnectionsProperty, value);
		}
	}

	public object PendingConnection
	{
		get
		{
			return GetValue(PendingConnectionProperty);
		}
		set
		{
			SetValue(PendingConnectionProperty, value);
		}
	}

	public new IList? SelectedItems
	{
		get
		{
			return base.SelectedItems;
		}
		set
		{
			base.SelectedItems = value;
		}
	}

	public bool DisableZooming
	{
		get
		{
			return GetValue(DisableZoomingProperty);
		}
		set
		{
			SetValue(DisableZoomingProperty, value);
		}
	}

	public bool DisablePanning
	{
		get
		{
			return GetValue(DisablePanningProperty);
		}
		set
		{
			SetValue(DisablePanningProperty, value);
		}
	}

	public bool EnableRealtimeSelection
	{
		get
		{
			return GetValue(EnableRealtimeSelectionProperty);
		}
		set
		{
			SetValue(EnableRealtimeSelectionProperty, value);
		}
	}

	public ICommand? ConnectionStartedCommand
	{
		get
		{
			return _connectionStartedCommand;
		}
		set
		{
			SetAndRaise<ICommand>(ConnectionStartedCommandProperty, ref _connectionStartedCommand, value);
		}
	}

	public ICommand? ConnectionCompletedCommand
	{
		get
		{
			return _connectionCompletedCommand;
		}
		set
		{
			SetAndRaise<ICommand>(ConnectionCompletedCommandProperty, ref _connectionCompletedCommand, value);
		}
	}

	public ICommand? DisconnectConnectorCommand
	{
		get
		{
			return _disconnectConnectorCommand;
		}
		set
		{
			SetAndRaise<ICommand>(DisconnectConnectorCommandProperty, ref _disconnectConnectorCommand, value);
		}
	}

	public ICommand? RemoveConnectionCommand
	{
		get
		{
			return _removeConnectionCommand;
		}
		set
		{
			SetAndRaise<ICommand>(RemoveConnectionCommandProperty, ref _removeConnectionCommand, value);
		}
	}

	public ICommand? ItemsDragStartedCommand
	{
		get
		{
			return _itemsDragStartedCommand;
		}
		set
		{
			SetAndRaise<ICommand>(ItemsDragStartedCommandProperty, ref _itemsDragStartedCommand, value);
		}
	}

	public ICommand? ItemsDragCompletedCommand
	{
		get
		{
			return _itemsDragCompletedCommand;
		}
		set
		{
			SetAndRaise<ICommand>(ItemsDragCompletedCommandProperty, ref _itemsDragCompletedCommand, value);
		}
	}

	public ICommand? ItemsSelectStartedCommand
	{
		get
		{
			return _itemsSelectStartedCommand;
		}
		set
		{
			SetAndRaise<ICommand>(ItemsSelectStartedCommandProperty, ref _itemsSelectStartedCommand, value);
		}
	}

	public ICommand? ItemsSelectCompletedCommand
	{
		get
		{
			return _itemsSelectCompletedCommand;
		}
		set
		{
			SetAndRaise<ICommand>(ItemsSelectCompletedCommandProperty, ref _itemsSelectCompletedCommand, value);
		}
	}

	public static double HandleRightClickAfterPanningThreshold { get; set; }

	public static bool EnableSnappingCorrection { get; set; }

	public static double AutoPanningTickRate { get; set; }

	public static bool EnableRenderingContainersOptimizations { get; set; }

	public static uint OptimizeRenderingMinimumContainers { get; set; }

	public static double OptimizeRenderingZoomOutPercent { get; set; }

	public static double FitToScreenExtentMargin { get; set; }

	public static bool EnableDraggingContainersOptimizations { get; set; }

	public bool IsBulkUpdatingItems { get; protected set; }

	protected internal Panel ItemsHost => base.ItemsPanelRoot;

	protected internal IReadOnlyList<ItemContainer> SelectedContainers
	{
		get
		{
			IList selectedItems = base.SelectedItems;
			List<ItemContainer> list = new List<ItemContainer>(selectedItems.Count);
			for (int i = 0; i < selectedItems.Count; i++)
			{
				ItemContainer itemContainer = (ItemContainer)ContainerFromItem(selectedItems[i]);
				if (itemContainer != null)
				{
					list.Add(itemContainer);
				}
			}
			return list;
		}
	}

	public EditorState State => _states.Peek();

	public IList<RoutedCommandBinding> CommandBindings { get; } = new List<RoutedCommandBinding>();

	public event EventHandler<RoutedEventArgs> ViewportUpdated
	{
		add
		{
			AddHandler(ViewportUpdatedEvent, value);
		}
		remove
		{
			RemoveHandler(ViewportUpdatedEvent, value);
		}
	}

	private static void OnViewportLocationChanged(NodifyEditor editor, AvaloniaPropertyChangedEventArgs<Point> args)
	{
		Point value = args.NewValue.Value;
		editor.TranslateTransform.X = (0.0 - value.X) * editor.ViewportZoom;
		editor.TranslateTransform.Y = (0.0 - value.Y) * editor.ViewportZoom;
		editor.OnViewportUpdated();
	}

	private static void OnViewportZoomChanged(NodifyEditor editor, AvaloniaPropertyChangedEventArgs<double> args)
	{
		double value = args.NewValue.Value;
		Point viewportLocation = editor.ViewportLocation;
		editor.ScaleTransform.ScaleX = value;
		editor.ScaleTransform.ScaleY = value;
		editor.TranslateTransform.X = (0.0 - viewportLocation.X) * value;
		editor.TranslateTransform.Y = (0.0 - viewportLocation.Y) * value;
		editor.ViewportSize = new Size(editor.Bounds.Width / value, editor.Bounds.Height / value);
		editor.ApplyRenderingOptimizations();
		editor.OnViewportUpdated();
	}

	private static void OnMinViewportZoomChanged(NodifyEditor editor, AvaloniaPropertyChangedEventArgs<double> args)
	{
		editor.CoerceValue(MaxViewportZoomProperty);
		editor.CoerceValue(ViewportZoomProperty);
	}

	private static double CoerceMinViewportZoom(AvaloniaObject avaloniaObject, double value)
	{
		if (!(value > 0.1))
		{
			return 0.1;
		}
		return value;
	}

	private static void OnMaxViewportZoomChanged(NodifyEditor nodifyEditor, AvaloniaPropertyChangedEventArgs<double> avaloniaPropertyChangedEventArgs)
	{
		nodifyEditor.CoerceValue(ViewportZoomProperty);
	}

	private static double CoerceMaxViewportZoom(AvaloniaObject avaloniaObject, double value)
	{
		double minViewportZoom = ((NodifyEditor)avaloniaObject).MinViewportZoom;
		if (!(value < minViewportZoom))
		{
			return value;
		}
		return minViewportZoom;
	}

	private static double ConstrainViewportZoomToRange(AvaloniaObject d, double value)
	{
		NodifyEditor nodifyEditor = (NodifyEditor)d;
		double minViewportZoom = nodifyEditor.MinViewportZoom;
		if (value < minViewportZoom)
		{
			return minViewportZoom;
		}
		double maxViewportZoom = nodifyEditor.MaxViewportZoom;
		if (!(value > maxViewportZoom))
		{
			return value;
		}
		return maxViewportZoom;
	}

	protected void OnViewportUpdated()
	{
		RaiseEvent(new RoutedEventArgs(ViewportUpdatedEvent, this));
	}

	internal void UnselectAll()
	{
		base.Selection.Clear();
	}

	private void ApplyRenderingOptimizations()
	{
	}

	private static void OnDisableAutoPanningChanged(NodifyEditor editor, AvaloniaPropertyChangedEventArgs<bool> args)
	{
		editor.OnDisableAutoPanningChanged(args.NewValue.Value);
	}

	private void OnIsSelectingChanged(bool value)
	{
		if (value)
		{
			OnItemsSelectStarted();
		}
		else
		{
			OnItemSelectCompleted();
		}
	}

	private void OnItemSelectCompleted()
	{
		ICommand? itemsSelectCompletedCommand = ItemsSelectCompletedCommand;
		if (itemsSelectCompletedCommand != null && itemsSelectCompletedCommand.CanExecute(null))
		{
			ItemsSelectCompletedCommand.Execute(null);
		}
	}

	private void OnItemsSelectStarted()
	{
		ICommand? itemsSelectStartedCommand = ItemsSelectStartedCommand;
		if (itemsSelectStartedCommand != null && itemsSelectStartedCommand.CanExecute(null))
		{
			ItemsSelectStartedCommand.Execute(null);
		}
	}

	private static void OnSelectedItemsSourceChanged(NodifyEditor d, AvaloniaPropertyChangedEventArgs<IList?> e)
	{
		d.OnSelectedItemsSourceChanged(e.OldValue.Value, e.NewValue.Value);
	}

	private static uint OnCoerceGridCellSize(AvaloniaObject avaloniaObject, uint value)
	{
		if (value == 0)
		{
			return 1u;
		}
		return value;
	}

	private static void OnGridCellSizeChanged(NodifyEditor nodifyEditor, AvaloniaPropertyChangedEventArgs<uint> avaloniaPropertyChangedEventArgs)
	{
	}

	private static void OnDisablePanningChanged(NodifyEditor editor, AvaloniaPropertyChangedEventArgs<bool> avaloniaPropertyChangedEventArgs)
	{
		editor.OnDisableAutoPanningChanged(editor.DisableAutoPanning || editor.DisablePanning);
	}

	static NodifyEditor()
	{
		ViewportZoomProperty = AvaloniaProperty.Register<NodifyEditor, double>("ViewportZoom", 1.0, inherits: false, BindingMode.TwoWay, null, ConstrainViewportZoomToRange);
		MinViewportZoomProperty = AvaloniaProperty.Register<NodifyEditor, double>("MinViewportZoom", 0.1, inherits: false, BindingMode.OneWay, null, CoerceMinViewportZoom);
		MaxViewportZoomProperty = AvaloniaProperty.Register<NodifyEditor, double>("MaxViewportZoom", 2.0, inherits: false, BindingMode.OneWay, null, CoerceMaxViewportZoom);
		ViewportLocationProperty = AvaloniaProperty.Register<NodifyEditor, Point>("ViewportLocation", default(Point), inherits: false, BindingMode.TwoWay);
		ViewportSizeProperty = AvaloniaProperty.Register<NodifyEditor, Size>("ViewportSize");
		ItemsExtentProperty = AvaloniaProperty.Register<NodifyEditor, Rect>("ItemsExtent");
		DecoratorsExtentProperty = AvaloniaProperty.Register<NodifyEditor, Rect>("DecoratorsExtent");
		ViewportTransformProperty = AvaloniaProperty.RegisterDirect("ViewportTransform", (NodifyEditor o) => o.ViewportTransform);
		ViewportUpdatedEvent = RoutedEvent.Register<NodifyEditor, RoutedEventArgs>("ViewportUpdated", RoutingStrategies.Bubble);
		BringIntoViewSpeedProperty = AvaloniaProperty.Register<NodifyEditor, double>("BringIntoViewSpeed", 1000.0);
		BringIntoViewMaxDurationProperty = AvaloniaProperty.Register<NodifyEditor, double>("BringIntoViewMaxDuration", 1.0);
		DisplayConnectionsOnTopProperty = AvaloniaProperty.Register<NodifyEditor, bool>("DisplayConnectionsOnTop", defaultValue: false);
		DisableAutoPanningProperty = AvaloniaProperty.Register<NodifyEditor, bool>("DisableAutoPanning", defaultValue: false);
		AutoPanSpeedProperty = AvaloniaProperty.Register<NodifyEditor, double>("AutoPanSpeed", 15.0);
		AutoPanEdgeDistanceProperty = AvaloniaProperty.Register<NodifyEditor, double>("AutoPanEdgeDistance", 15.0);
		ConnectionTemplateProperty = AvaloniaProperty.Register<NodifyEditor, DataTemplate>("ConnectionTemplate");
		DecoratorTemplateProperty = AvaloniaProperty.Register<NodifyEditor, DataTemplate>("DecoratorTemplate");
		PendingConnectionTemplateProperty = AvaloniaProperty.Register<NodifyEditor, DataTemplate>("PendingConnectionTemplate");
		SelectionRectangleThemeProperty = AvaloniaProperty.Register<NodifyEditor, ControlTheme>("SelectionRectangleTheme");
		DecoratorContainerThemeProperty = AvaloniaProperty.Register<NodifyEditor, ControlTheme>("DecoratorContainerTheme");
		SelectedAreaProperty = AvaloniaProperty.RegisterDirect("SelectedArea", (NodifyEditor o) => o.SelectedArea);
		IsSelectingProperty = AvaloniaProperty.RegisterDirect("IsSelecting", (NodifyEditor o) => o.IsSelecting, null, unsetValue: false);
		IsPanningProperty = AvaloniaProperty.RegisterDirect("IsPanning", (NodifyEditor o) => o.IsPanning, null, unsetValue: false);
		MouseLocationProperty = AvaloniaProperty.RegisterDirect("MouseLocation", (NodifyEditor o) => o.MouseLocation);
		ConnectionsProperty = AvaloniaProperty.Register<NodifyEditor, IEnumerable>("Connections");
		SelectedItemsProperty = SelectingItemsControl.SelectedItemsProperty;
		PendingConnectionProperty = AvaloniaProperty.Register<NodifyEditor, object>("PendingConnection");
		GridCellSizeProperty = AvaloniaProperty.Register<NodifyEditor, uint>("GridCellSize", 1u, inherits: false, BindingMode.OneWay, null, OnCoerceGridCellSize);
		DisableZoomingProperty = AvaloniaProperty.Register<NodifyEditor, bool>("DisableZooming", defaultValue: false);
		DisablePanningProperty = AvaloniaProperty.Register<NodifyEditor, bool>("DisablePanning", defaultValue: false);
		EnableRealtimeSelectionProperty = AvaloniaProperty.Register<NodifyEditor, bool>("EnableRealtimeSelection", defaultValue: false);
		DecoratorsProperty = AvaloniaProperty.Register<NodifyEditor, IEnumerable>("Decorators");
		ConnectionCompletedCommandProperty = AvaloniaProperty.RegisterDirect("ConnectionCompletedCommand", (NodifyEditor o) => o.ConnectionCompletedCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.ConnectionCompletedCommand = v;
		});
		ConnectionStartedCommandProperty = AvaloniaProperty.RegisterDirect("ConnectionStartedCommand", (NodifyEditor o) => o.ConnectionStartedCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.ConnectionStartedCommand = v;
		});
		DisconnectConnectorCommandProperty = AvaloniaProperty.RegisterDirect("DisconnectConnectorCommand", (NodifyEditor o) => o.DisconnectConnectorCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.DisconnectConnectorCommand = v;
		});
		RemoveConnectionCommandProperty = AvaloniaProperty.RegisterDirect("RemoveConnectionCommand", (NodifyEditor o) => o.RemoveConnectionCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.RemoveConnectionCommand = v;
		});
		ItemsDragStartedCommandProperty = AvaloniaProperty.RegisterDirect("ItemsDragStartedCommand", (NodifyEditor o) => o.ItemsDragStartedCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.ItemsDragStartedCommand = v;
		});
		ItemsDragCompletedCommandProperty = AvaloniaProperty.RegisterDirect("ItemsDragCompletedCommand", (NodifyEditor o) => o.ItemsDragCompletedCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.ItemsDragCompletedCommand = v;
		});
		ItemsSelectStartedCommandProperty = AvaloniaProperty.RegisterDirect("ItemsSelectStartedCommand", (NodifyEditor o) => o.ItemsSelectStartedCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.ItemsSelectStartedCommand = v;
		});
		ItemsSelectCompletedCommandProperty = AvaloniaProperty.RegisterDirect("ItemsSelectCompletedCommand", (NodifyEditor o) => o.ItemsSelectCompletedCommand, delegate(NodifyEditor o, ICommand? v)
		{
			o.ItemsSelectCompletedCommand = v;
		});
		HandleRightClickAfterPanningThreshold = 12.0;
		EnableSnappingCorrection = true;
		AutoPanningTickRate = 1.0;
		EnableRenderingContainersOptimizations = true;
		OptimizeRenderingMinimumContainers = 700u;
		OptimizeRenderingZoomOutPercent = 0.3;
		FitToScreenExtentMargin = 30.0;
		EnableDraggingContainersOptimizations = true;
		InputElement.FocusableProperty.OverrideMetadata(typeof(NodifyEditor), new StyledPropertyMetadata<bool>(true));
		ViewportZoomProperty.Changed.AddClassHandler<NodifyEditor, double>(OnViewportZoomChanged);
		DisableAutoPanningProperty.Changed.AddClassHandler<NodifyEditor, bool>(OnDisableAutoPanningChanged);
		MinViewportZoomProperty.Changed.AddClassHandler<NodifyEditor, double>(OnMinViewportZoomChanged);
		MaxViewportZoomProperty.Changed.AddClassHandler<NodifyEditor, double>(OnMaxViewportZoomChanged);
		ViewportLocationProperty.Changed.AddClassHandler<NodifyEditor, Point>(OnViewportLocationChanged);
		SelectedItemsProperty.Changed.AddClassHandler<NodifyEditor, IList>(OnSelectedItemsSourceChanged);
		GridCellSizeProperty.Changed.AddClassHandler<NodifyEditor, uint>(OnGridCellSizeChanged);
		DisablePanningProperty.Changed.AddClassHandler<NodifyEditor, bool>(OnDisablePanningChanged);
	}

	public NodifyEditor()
	{
		EditorCommands.Register(this);
		AddHandler(Connector.DisconnectEvent, new ConnectorEventHandler(OnConnectorDisconnected));
		AddHandler(Connector.PendingConnectionStartedEvent, new PendingConnectionEventHandler(OnConnectionStarted));
		AddHandler(Connector.PendingConnectionCompletedEvent, new PendingConnectionEventHandler(OnConnectionCompleted));
		AddHandler(BaseConnection.DisconnectEvent, new ConnectionEventHandler(OnRemoveConnection));
		AddHandler(ItemContainer.DragStartedEvent, new EventHandler<VectorEventArgs>(OnItemsDragStarted));
		AddHandler(ItemContainer.DragCompletedEvent, new EventHandler<DragCompletedEventArgs>(OnItemsDragCompleted));
		AddHandler(ItemContainer.DragDeltaEvent, new EventHandler<VectorEventArgs>(OnItemsDragDelta));
		TransformGroup value = new TransformGroup
		{
			Children = 
			{
				(Transform)ScaleTransform,
				(Transform)TranslateTransform
			}
		};
		SetAndRaise(ViewportTransformProperty, ref _viewportTransform, value);
		_states.Push(GetInitialState());
		base.SelectionMode = SelectionMode.Multiple;
		base.SizeChanged += OnRenderSizeChanged;
	}

	protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
	{
		base.OnApplyTemplate(e);
		OnDisableAutoPanningChanged(DisableAutoPanning);
		State.Enter(null);
	}

	protected override Control CreateContainerForItemOverride(object? item, int index, object? recycleKey)
	{
		return new ItemContainer(this)
		{
			RenderTransform = new TranslateTransform(),
			RenderTransformOrigin = new RelativePoint(0.0, 0.0, RelativeUnit.Relative)
		};
	}

	public void ZoomIn()
	{
		ZoomAtPosition(Math.Pow(2.0, 1.0 / 3.0), (Point)((Vector)ViewportLocation + ViewportSize.ToVector() / 2.0));
	}

	public void ZoomOut()
	{
		ZoomAtPosition(Math.Pow(2.0, -1.0 / 3.0), (Point)((Vector)ViewportLocation + ViewportSize.ToVector() / 2.0));
	}

	public void ZoomAtPosition(double zoom, Point location)
	{
		if (!DisableZooming)
		{
			double viewportZoom = ViewportZoom;
			ViewportZoom *= zoom;
			if (Math.Abs(viewportZoom - ViewportZoom) > 0.001)
			{
				zoom = ViewportZoom / viewportZoom;
				Vector vector = (Vector)location - (Vector)ViewportLocation;
				Vector vector2 = vector * zoom - vector;
				ViewportLocation += vector2 / zoom;
			}
		}
	}

	public async Task BringIntoView(Point point, bool animated = true, Action? onFinish = null)
	{
		Point newLocation = (Point)((Vector)point - ViewportSize.ToVector() / 2.0);
		if (animated && newLocation != ViewportLocation)
		{
			bool wasPanning = IsPanning;
			bool wasDisablePanning = DisablePanning;
			bool wasDisableZooming = DisableZooming;
			IsPanning = true;
			DisablePanning = true;
			DisableZooming = true;
			double length = newLocation.VectorSubtract(ViewportLocation).Length;
			double val = length / (BringIntoViewSpeed + length / 10.0) * ViewportZoom;
			val = Math.Max(0.1, Math.Min(val, BringIntoViewMaxDuration));
			await new Animation
			{
				Duration = TimeSpan.FromSeconds(val),
				Children = 
				{
					new KeyFrame
					{
						Setters = { (IAnimationSetter)new Setter(ViewportLocationProperty, ViewportLocation) },
						Cue = new Cue(0.0)
					},
					new KeyFrame
					{
						Setters = { (IAnimationSetter)new Setter(ViewportLocationProperty, newLocation) },
						Cue = new Cue(1.0)
					}
				}
			}.RunAsync(this);
			ViewportLocation = newLocation;
			IsPanning = wasPanning;
			DisablePanning = wasDisablePanning;
			DisableZooming = wasDisableZooming;
			onFinish?.Invoke();
		}
		else
		{
			ViewportLocation = newLocation;
			onFinish?.Invoke();
		}
	}

	public async Task BringIntoView(Rect rect, bool animated = true, Action? onFinish = null)
	{
		double num = rect.Right / ViewportZoom;
		double num2 = rect.Bottom / ViewportZoom;
		Rect rect2 = new Rect(ViewportSize);
		double x = 0.0;
		double y = 0.0;
		if (rect2.Right < num)
		{
			x = num - rect2.Right;
		}
		if (rect2.Bottom < num2)
		{
			y = num2 - rect2.Bottom;
		}
		Point point = (Point)((Vector)ViewportLocation + new Vector(x, y) + ViewportSize.ToVector() / 2.0);
		await BringIntoView(point, animated, onFinish);
	}

	public void FitToScreen(Rect? area = null)
	{
		Rect r = area ?? ItemsExtent;
		r = r.Inflate(FitToScreenExtentMargin, FitToScreenExtentMargin);
		if (r.Width > 0.0 && r.Height > 0.0)
		{
			double val = ViewportSize.Width / r.Width;
			double val2 = ViewportSize.Height / r.Height;
			double zoom = Math.Min(val, val2);
			Point point = new Point(r.X + r.Width / 2.0, r.Y + r.Height / 2.0);
			ZoomAtPosition(zoom, point);
			BringIntoView(point, animated: false);
		}
	}

	private void HandleAutoPanning(object? sender, EventArgs e)
	{
		if (!IsPanning && State.CurrentPointerArgs != null && this.IsPointerCapturedWithin(State.CurrentPointerArgs))
		{
			Point position = State.CurrentPointerArgs.GetPosition(this);
			double autoPanEdgeDistance = AutoPanEdgeDistance;
			double num = Math.Min(AutoPanSpeed, AutoPanSpeed * AutoPanningTickRate) / (ViewportZoom * 2.0);
			double num2 = ViewportLocation.X;
			double num3 = ViewportLocation.Y;
			if (position.X <= autoPanEdgeDistance)
			{
				num2 -= num;
			}
			else if (position.X >= base.Bounds.Width - autoPanEdgeDistance)
			{
				num2 += num;
			}
			if (position.Y <= autoPanEdgeDistance)
			{
				num3 -= num;
			}
			else if (position.Y >= base.Bounds.Height - autoPanEdgeDistance)
			{
				num3 += num;
			}
			ViewportLocation = new Point(num2, num3);
			MouseLocation = State.CurrentPointerArgs.GetPosition(ItemsHost);
			State.HandleAutoPanning();
		}
	}

	protected virtual void OnDisableAutoPanningChanged(bool shouldDisable)
	{
		if (shouldDisable)
		{
			_autoPanningTimer?.Stop();
			return;
		}
		if (_autoPanningTimer == null)
		{
			_autoPanningTimer = new DispatcherTimer(TimeSpan.FromMilliseconds(AutoPanningTickRate), DispatcherPriority.Background, HandleAutoPanning);
			return;
		}
		_autoPanningTimer.Interval = TimeSpan.FromMilliseconds(AutoPanningTickRate);
		_autoPanningTimer.Start();
	}

	private void OnConnectorDisconnected(object sender, ConnectorEventArgs e)
	{
		if (!e.Handled)
		{
			ICommand? disconnectConnectorCommand = DisconnectConnectorCommand;
			if (disconnectConnectorCommand != null && disconnectConnectorCommand.CanExecute(e.Connector))
			{
				DisconnectConnectorCommand.Execute(e.Connector);
				e.Handled = true;
			}
		}
	}

	private void OnConnectionStarted(object sender, PendingConnectionEventArgs e)
	{
		if (!e.Canceled && ConnectionStartedCommand != null)
		{
			e.Canceled = !ConnectionStartedCommand.CanExecute(e.SourceConnector);
			if (!e.Canceled)
			{
				ConnectionStartedCommand.Execute(e.SourceConnector);
			}
		}
	}

	private void OnConnectionCompleted(object sender, PendingConnectionEventArgs e)
	{
		if (!e.Canceled)
		{
			(object, object) tuple = (e.SourceConnector, e.TargetConnector);
			ICommand? connectionCompletedCommand = ConnectionCompletedCommand;
			if (connectionCompletedCommand != null && connectionCompletedCommand.CanExecute(tuple))
			{
				ConnectionCompletedCommand.Execute(tuple);
			}
		}
	}

	private void OnRemoveConnection(object sender, ConnectionEventArgs e)
	{
		ICommand? removeConnectionCommand = RemoveConnectionCommand;
		if (removeConnectionCommand != null && removeConnectionCommand.CanExecute(e.Connection))
		{
			RemoveConnectionCommand.Execute(e.Connection);
		}
	}

	protected virtual EditorState GetInitialState()
	{
		return new EditorDefaultState(this);
	}

	public void PushState(EditorState state)
	{
		EditorState state2 = State;
		_states.Push(state);
		state.Enter(state2);
	}

	public void PopState()
	{
		if (_states.Count > 1)
		{
			EditorState editorState = _states.Pop();
			editorState.Exit();
			State.ReEnter(editorState);
		}
	}

	public void PopAllStates()
	{
		while (_states.Count > 1)
		{
			PopState();
		}
	}

	protected override void OnPointerPressed(PointerPressedEventArgs e)
	{
		if (e.Pointer.Captured == null || this.IsMouseCaptured(e))
		{
			Focus();
			e.Pointer.Capture(this);
			MouseLocation = e.GetPosition(ItemsHost);
			State.HandlePointerPressed(e);
		}
	}

	protected override void OnPointerReleased(PointerReleasedEventArgs e)
	{
		MouseLocation = e.GetPosition(ItemsHost);
		State.HandlePointerReleased(e);
		PointerPointProperties pointerPointProperties = e.GetPointerPointProperties();
		if (this.IsMouseCaptured(e) && !pointerPointProperties.IsLeftButtonPressed && !pointerPointProperties.IsMiddleButtonPressed && !pointerPointProperties.IsRightButtonPressed)
		{
			this.ReleaseMouseCapture(e);
		}
		if (e.Pointer.Captured == this)
		{
			e.Pointer.Capture(null);
		}
		if (IsSelecting)
		{
			e.Handled = true;
		}
	}

	protected override void OnPointerMoved(PointerEventArgs e)
	{
		MouseLocation = e.GetPosition(ItemsHost);
		State.HandlePointerMove(e);
	}

	protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e)
	{
		PopAllStates();
	}

	protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
	{
		State.HandlePointerWheel(e);
		if (!e.Handled && EditorGestures.Zoom == e.KeyModifiers)
		{
			double num = e.Delta.Length * (double)Math.Sign(e.Delta.X + e.Delta.Y);
			double zoom = Math.Pow(2.0, num / 3.0);
			ZoomAtPosition(zoom, e.GetPosition(ItemsHost));
			if (e.Source is NodifyEditor || (e.Source is Visual visual && visual.FindAncestorOfType<NodifyEditor>() == this))
			{
				e.Handled = true;
			}
		}
	}

	protected override void OnKeyUp(KeyEventArgs e)
	{
		State.HandleKeyUp(e);
	}

	protected override void OnKeyDown(KeyEventArgs e)
	{
		State.HandleKeyDown(e);
	}

	private void OnSelectedItemsSourceChanged(IList? oldValue, IList? newValue)
	{
		if (oldValue is INotifyCollectionChanged notifyCollectionChanged)
		{
			notifyCollectionChanged.CollectionChanged -= OnSelectedItemsChanged;
		}
		if (newValue is INotifyCollectionChanged notifyCollectionChanged2)
		{
			notifyCollectionChanged2.CollectionChanged += OnSelectedItemsChanged;
		}
	}

	private void OnSelectedItemsChanged(object? sender, NotifyCollectionChangedEventArgs e)
	{
	}

	internal void ApplyPreviewingSelection()
	{
		IList items = base.Items;
		IsSelecting = true;
		base.Selection.BeginBatchUpdate();
		for (int i = 0; i < items.Count; i++)
		{
			ItemContainer itemContainer = (ItemContainer)base.ItemContainerGenerator.ContainerFromIndex(i);
			if (itemContainer.IsPreviewingSelection == true)
			{
				base.Selection.Select(i);
			}
			else if (itemContainer.IsPreviewingSelection == false)
			{
				base.Selection.Deselect(i);
			}
			itemContainer.IsPreviewingSelection = null;
		}
		base.Selection.EndBatchUpdate();
		IsSelecting = false;
	}

	internal void ClearPreviewingSelection()
	{
		IList items = base.Items;
		for (int i = 0; i < items.Count; i++)
		{
			((ItemContainer)base.ItemContainerGenerator.ContainerFromIndex(i)).IsPreviewingSelection = null;
		}
	}

	public void InvertSelection(Rect area, bool fit = false)
	{
		IList items = base.Items;
		IsSelecting = true;
		base.Selection.BeginBatchUpdate();
		for (int i = 0; i < items.Count; i++)
		{
			ItemContainer itemContainer = (ItemContainer)base.ItemContainerGenerator.ContainerFromIndex(i);
			if (itemContainer.IsSelectableInArea(area, fit))
			{
				_ = items[i];
				if (itemContainer.IsSelected)
				{
					base.Selection.Deselect(i);
				}
				else
				{
					base.Selection.Select(i);
				}
			}
		}
		base.Selection.EndBatchUpdate();
		IsSelecting = false;
	}

	public void SelectArea(Rect area, bool append = false, bool fit = false)
	{
		if (!append)
		{
			base.Selection.Clear();
		}
		IList items = base.Items;
		IsSelecting = true;
		base.Selection.BeginBatchUpdate();
		for (int i = 0; i < items.Count; i++)
		{
			if (((ItemContainer)base.ItemContainerGenerator.ContainerFromIndex(i)).IsSelectableInArea(area, fit))
			{
				base.Selection.Select(i);
			}
		}
		base.Selection.EndBatchUpdate();
		IsSelecting = false;
	}

	public void SelectAll()
	{
		IsSelecting = true;
		base.Selection.BeginBatchUpdate();
		base.Selection.SelectAll();
		base.Selection.EndBatchUpdate();
		IsSelecting = false;
	}

	public void UnselectArea(Rect area, bool fit = false)
	{
		IReadOnlyList<object> selectedItems = base.Selection.SelectedItems;
		IsSelecting = true;
		base.Selection.BeginBatchUpdate();
		for (int i = 0; i < selectedItems.Count; i++)
		{
			if (((ItemContainer)ContainerFromItem(selectedItems[i])).IsSelectableInArea(area, fit))
			{
				int index = base.Items.IndexOf(selectedItems[i]);
				base.Selection.Deselect(index);
			}
		}
		base.Selection.EndBatchUpdate();
		IsSelecting = false;
	}

	private void OnItemsDragDelta(object sender, VectorEventArgs e)
	{
		_draggingStrategy?.Update(e.Vector);
	}

	private void OnItemsDragCompleted(object sender, DragCompletedEventArgs e)
	{
		if (e.Canceled && ItemContainer.AllowDraggingCancellation)
		{
			_draggingStrategy?.Abort(e.Vector);
		}
		else
		{
			IsBulkUpdatingItems = true;
			_draggingStrategy?.End(e.Vector);
			IsBulkUpdatingItems = false;
			ItemsHost.InvalidateArrange();
		}
		ICommand? itemsDragCompletedCommand = ItemsDragCompletedCommand;
		if (itemsDragCompletedCommand != null && itemsDragCompletedCommand.CanExecute(null))
		{
			ItemsDragCompletedCommand.Execute(null);
		}
	}

	private void OnItemsDragStarted(object sender, VectorEventArgs e)
	{
		IReadOnlyList<object?> selectedItems = base.Selection.SelectedItems;
		if (EnableDraggingContainersOptimizations)
		{
			_draggingStrategy = new DraggingOptimized(this);
		}
		else
		{
			_draggingStrategy = new DraggingSimple(this);
		}
		_draggingStrategy.Start(e.Vector);
		if (selectedItems.Count > 0)
		{
			ICommand? itemsDragStartedCommand = ItemsDragStartedCommand;
			if (itemsDragStartedCommand != null && itemsDragStartedCommand.CanExecute(null))
			{
				ItemsDragStartedCommand.Execute(null);
			}
			e.Handled = true;
		}
	}

	protected void OnRenderSizeChanged(object? sender, SizeChangedEventArgs args)
	{
		double viewportZoom = ViewportZoom;
		NodifyEditor nodifyEditor = (NodifyEditor)sender;
		ViewportSize = new Size(nodifyEditor.Bounds.Width / viewportZoom, nodifyEditor.Bounds.Height / viewportZoom);
		OnViewportUpdated();
	}
}
