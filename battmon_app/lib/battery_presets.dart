part of 'battery_settings.dart';

const _presets = MethodChannel('battmon/presets');
typedef _Preset = ({String name, _Settings settings});

void _presetMessage(BuildContext context, String message) {
  ScaffoldMessenger.of(context)
    ..hideCurrentSnackBar()
    ..showSnackBar(SnackBar(content: Text(message)));
}

Future<Map<String, Uint8List>?> _readPresets(BuildContext context) async {
  try {
    return await _presets.invokeMapMethod<String, Uint8List>('list') ?? {};
  } on PlatformException {
    if (context.mounted) {
      _presetMessage(context, 'Could not read presets on this phone.');
    }
    return null;
  }
}

Future<bool> _confirmPreset(
  BuildContext context,
  String action,
  String name,
) async {
  return await showDialog<bool>(
        context: context,
        builder: (dialog) => AlertDialog(
          title: Text('$action preset?'),
          content: Text(
            'This will ${action.toLowerCase()} “$name” on this phone. The connected module will stay unchanged.',
          ),
          actions: [
            TextButton(
              onPressed: () => Navigator.pop(dialog),
              child: const Text('Cancel'),
            ),
            FilledButton(
              onPressed: () => Navigator.pop(dialog, true),
              child: Text(action),
            ),
          ],
        ),
      ) ??
      false;
}

Future<String?> _savePreset(
  BuildContext context,
  _Settings settings,
  String? initial,
) async {
  final stored = await _readPresets(context);
  if (!context.mounted || stored == null) return null;
  final form = GlobalKey<FormState>();
  String name = initial ?? '';
  final accepted = await showDialog<bool>(
    context: context,
    builder: (dialog) => AlertDialog(
      scrollable: true,
      title: const Text('Save as preset'),
      content: Form(
        key: form,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            const Text(
              'Save these settings on this phone for any module. Starting charge is excluded.',
            ),
            const SizedBox(height: 16),
            TextFormField(
              autofocus: true,
              initialValue: initial,
              decoration: const InputDecoration(
                labelText: 'Preset name',
                hintText: 'House batteries',
              ),
              validator: (value) {
                name = value?.trim() ?? '';
                if (name.isEmpty ||
                    name.runes.length > 40 ||
                    RegExp(r'[\x00-\x1f\x7f-\x9f\u2028\u2029]')
                        .hasMatch(name)) {
                  return 'Enter a name of 1 to 40 characters.';
                }
                return null;
              },
            ),
          ],
        ),
      ),
      actions: [
        TextButton(
          onPressed: () => Navigator.pop(dialog),
          child: const Text('Cancel'),
        ),
        FilledButton(
          onPressed: () {
            if (form.currentState!.validate()) Navigator.pop(dialog, true);
          },
          child: const Text('Save preset'),
        ),
      ],
    ),
  );
  if (!context.mounted || accepted != true) return null;
  if (stored.containsKey(name) &&
      !await _confirmPreset(context, 'Replace', name)) {
    return null;
  }
  if (!context.mounted) return null;
  try {
    await _presets.invokeMethod<void>('save', {
      'name': name,
      'settings': settings.encode(),
    });
    return name;
  } on PlatformException {
    if (context.mounted) {
      _presetMessage(context, 'Could not save the preset on this phone.');
    }
    return null;
  }
}

String _presetDescription(_Settings settings) {
  final bank =
      '${_profiles[settings.profile]} · ${_decimal(settings.capacity / 1000)} Ah';
  final factors = settings.factors;
  if (factors == null) return bank;
  return '$bank\nEfficiency ${_decimal(factors.efficiency / 100)}% · '
      'Peukert ${_decimal(factors.peukert / 1000)}';
}

Future<_Preset?> _choosePreset(BuildContext context) async {
  final stored = await _readPresets(context);
  if (!context.mounted || stored == null) return null;
  final names = stored.keys.toList()
    ..sort((a, b) => a.toLowerCase().compareTo(b.toLowerCase()));
  return showDialog<_Preset>(
    context: context,
    builder: (dialog) => AlertDialog(
      title: const Text('Saved presets'),
      scrollable: true,
      content: SizedBox(
        width: 400,
        child: Column(
          mainAxisSize: MainAxisSize.min,
          children: [
            Text(
              names.isEmpty
                  ? 'No presets on this phone yet. Use Save as preset below the battery settings.'
                  : 'Select a preset to fill the form. Review it before saving to BattMon.',
            ),
            for (final name in names)
              Builder(
                builder: (row) {
                  final settings = _Settings.decode(stored[name], preset: true);
                  return ListTile(
                    contentPadding: EdgeInsets.zero,
                    title: Text(name),
                    isThreeLine: settings?.factors != null,
                    subtitle: Text(
                      settings == null
                          ? 'Unreadable preset'
                          : _presetDescription(settings),
                    ),
                    onTap: settings == null
                        ? null
                        : () => Navigator.pop(dialog, (
                            name: name,
                            settings: settings,
                          )),
                    trailing: IconButton(
                      tooltip: 'Delete $name',
                      icon: const Icon(Icons.delete_outline),
                      onPressed: () async {
                        if (!await _confirmPreset(dialog, 'Delete', name) ||
                            !dialog.mounted) {
                          return;
                        }
                        try {
                          await _presets.invokeMethod<void>('delete', {
                            'name': name,
                          });
                          if (dialog.mounted) Navigator.pop(dialog);
                        } on PlatformException {
                          if (dialog.mounted) Navigator.pop(dialog);
                          if (context.mounted) {
                            _presetMessage(
                              context,
                              'Could not delete the preset.',
                            );
                          }
                        }
                      },
                    ),
                  );
                },
              ),
          ],
        ),
      ),
      actions: [
        TextButton(
          onPressed: () => Navigator.pop(dialog),
          child: const Text('Cancel'),
        ),
      ],
    ),
  );
}
