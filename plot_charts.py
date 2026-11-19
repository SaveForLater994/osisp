import argparse
import os
import sys
import pandas as pd
import numpy as np
import matplotlib.pyplot as plt


def setup_style():
    plt.rcParams['font.sans-serif'] = ['DejaVu Sans', 'Arial', 'sans-serif']
    plt.rcParams['axes.unicode_minus'] = False
    plt.rcParams['figure.facecolor'] = 'white'
    plt.rcParams['axes.facecolor'] = 'white'


def plot_execution_time(df_series: pd.DataFrame, series_label: str, out_path: str):
    """
    График 1: Сравнение среднего времени выполнения (мс) для Mutex и SRW Lock
    при изменении соотношения читателей и писателей (2W/4R и 4W/2R).
    """
    grouped = (
        df_series.groupby(['Writers', 'Readers', 'Mode'], as_index=False)['ElapsedMs']
        .mean()
    )

    topologies = [(2, 4), (4, 2)]
    labels = [
        '2 Писателя / 4 Читателя\n(Преобладание чтения)',
        '4 Писателя / 2 Читателя\n(Преобладание записи)'
    ]

    mutex_vals = []
    srw_vals = []
    for w, r in topologies:
        m_row = grouped[(grouped['Writers'] == w) & (grouped['Readers'] == r) & (grouped['Mode'] == 'mutex')]
        s_row = grouped[(grouped['Writers'] == w) & (grouped['Readers'] == r) & (grouped['Mode'] == 'srw')]
        mutex_vals.append(float(m_row['ElapsedMs'].iloc[0]) if not m_row.empty else 0.0)
        srw_vals.append(float(s_row['ElapsedMs'].iloc[0]) if not s_row.empty else 0.0)

    x = np.arange(len(labels))
    width = 0.35

    fig, ax = plt.subplots(figsize=(8.0, 4.5), dpi=200)
    rects1 = ax.bar(x - width / 2, mutex_vals, width, label='Mutex (взаимное исключение)', color='#2b5c8f')
    rects2 = ax.bar(x + width / 2, srw_vals, width, label='SRW Lock (разделяемый/эксклюзивный)', color='#d96b27')

    ops = int(df_series['OpsPerThread'].iloc[0])
    ax.set_ylabel('Среднее время выполнения, мс', fontsize=11)
    ax.set_title(
        f'Среднее время выполнения при изменении конфигурации потоков\n'
        f'({series_label}, OPS={ops}, усреднение по 3 запускам)',
        fontsize=11.5,
        pad=12
    )
    ax.set_xticks(x)
    ax.set_xticklabels(labels, fontsize=10)
    max_val = max(mutex_vals + srw_vals + [1.0])
    ax.set_ylim(0, max_val * 1.18)
    ax.grid(axis='y', linestyle='--', alpha=0.55)
    ax.legend(frameon=True, fontsize=9.5, loc='upper left')

    for rect in rects1:
        h = rect.get_height()
        ax.annotate(
            f'{h:.1f}',
            xy=(rect.get_x() + rect.get_width() / 2, h),
            xytext=(0, 3),
            textcoords='offset points',
            ha='center',
            va='bottom',
            fontsize=9.5,
            fontweight='bold'
        )
    for rect in rects2:
        h = rect.get_height()
        ax.annotate(
            f'{h:.1f}',
            xy=(rect.get_x() + rect.get_width() / 2, h),
            xytext=(0, 3),
            textcoords='offset points',
            ha='center',
            va='bottom',
            fontsize=9.5,
            fontweight='bold'
        )

    plt.tight_layout()
    plt.savefig(out_path)
    plt.close(fig)
    print(f'[OK] Сохранён график времени выполнения: {out_path}')


def plot_wait_times(df_series: pd.DataFrame, series_label: str, out_path: str):
    """
    График 2: Сравнение среднего времени ожидания блокировки (мс)
    писателями и читателями для всех исследуемых конфигураций.
    """
    grouped = (
        df_series.groupby(['Mode', 'Writers', 'Readers'], as_index=False)[['AvgWriterWaitMs', 'AvgReaderWaitMs']]
        .mean()
    )

    order = [
        ('mutex', 2, 4, 'Mutex\n(2W / 4R)'),
        ('srw',   2, 4, 'SRW Lock\n(2W / 4R)'),
        ('mutex', 4, 2, 'Mutex\n(4W / 2R)'),
        ('srw',   4, 2, 'SRW Lock\n(4W / 2R)')
    ]

    x_labels = []
    w_waits = []
    r_waits = []

    for mode, w, r, lbl in order:
        row = grouped[(grouped['Mode'] == mode) & (grouped['Writers'] == w) & (grouped['Readers'] == r)]
        x_labels.append(lbl)
        w_waits.append(float(row['AvgWriterWaitMs'].iloc[0]) if not row.empty else 0.0)
        r_waits.append(float(row['AvgReaderWaitMs'].iloc[0]) if not row.empty else 0.0)

    x = np.arange(len(x_labels))
    width = 0.35

    fig, ax = plt.subplots(figsize=(8.0, 4.5), dpi=200)
    b1 = ax.bar(x - width / 2, w_waits, width, label='Среднее ожидание писателя, мс', color='#2b5c8f')
    b2 = ax.bar(x + width / 2, r_waits, width, label='Среднее ожидание читателя, мс', color='#d96b27')

    ops = int(df_series['OpsPerThread'].iloc[0])
    ax.set_ylabel('Среднее время ожидания блокировки, мс', fontsize=11)
    ax.set_title(
        f'Среднее время ожидания блокировки читателями и писателями\n'
        f'({series_label}, OPS={ops}, усреднение по 3 запускам)',
        fontsize=11.5,
        pad=12
    )
    ax.set_xticks(x)
    ax.set_xticklabels(x_labels, fontsize=10)
    max_wait = max(w_waits + r_waits + [0.1])
    ax.set_ylim(0, max_wait * 1.22)
    ax.grid(axis='y', linestyle='--', alpha=0.55)
    ax.legend(frameon=True, fontsize=9.5, loc='upper left')

    for rect in b1:
        h = rect.get_height()
        ax.annotate(
            f'{h:.2f}',
            xy=(rect.get_x() + rect.get_width() / 2, h),
            xytext=(0, 3),
            textcoords='offset points',
            ha='center',
            va='bottom',
            fontsize=9,
            fontweight='bold'
        )
    for rect in b2:
        h = rect.get_height()
        ax.annotate(
            f'{h:.2f}',
            xy=(rect.get_x() + rect.get_width() / 2, h),
            xytext=(0, 3),
            textcoords='offset points',
            ha='center',
            va='bottom',
            fontsize=9,
            fontweight='bold'
        )

    plt.tight_layout()
    plt.savefig(out_path)
    plt.close(fig)
    print(f'[OK] Сохранён график времени ожидания: {out_path}')


def plot_throughput(df_series: pd.DataFrame, series_label: str, out_path: str):
    """
    График 3 (дополнительный): Пропускная способность (операций/сек)
    для Mutex и SRW Lock.
    """
    grouped = (
        df_series.groupby(['Writers', 'Readers', 'Mode'], as_index=False)['ThroughputOpsSec']
        .mean()
    )

    topologies = [(2, 4), (4, 2)]
    labels = ['2 Писателя / 4 Читателя', '4 Писателя / 2 Читателя']

    mutex_thr = []
    srw_thr = []
    for w, r in topologies:
        m_row = grouped[(grouped['Writers'] == w) & (grouped['Readers'] == r) & (grouped['Mode'] == 'mutex')]
        s_row = grouped[(grouped['Writers'] == w) & (grouped['Readers'] == r) & (grouped['Mode'] == 'srw')]
        mutex_thr.append(float(m_row['ThroughputOpsSec'].iloc[0]) if not m_row.empty else 0.0)
        srw_thr.append(float(s_row['ThroughputOpsSec'].iloc[0]) if not s_row.empty else 0.0)

    x = np.arange(len(labels))
    width = 0.35

    fig, ax = plt.subplots(figsize=(8.0, 4.5), dpi=200)
    r1 = ax.bar(x - width / 2, mutex_thr, width, label='Mutex', color='#2b5c8f')
    r2 = ax.bar(x + width / 2, srw_thr, width, label='SRW Lock', color='#2e8b57')

    ops = int(df_series['OpsPerThread'].iloc[0])
    ax.set_ylabel('Пропускная способность, оп/с', fontsize=11)
    ax.set_title(
        f'Сравнение пропускной способности (операций в секунду)\n'
        f'({series_label}, OPS={ops})',
        fontsize=11.5,
        pad=12
    )
    ax.set_xticks(x)
    ax.set_xticklabels(labels, fontsize=10)
    max_thr = max(mutex_thr + srw_thr + [1.0])
    ax.set_ylim(0, max_thr * 1.18)
    ax.grid(axis='y', linestyle='--', alpha=0.55)
    ax.legend(frameon=True, fontsize=9.5, loc='upper right')

    for rect in r1:
        h = rect.get_height()
        ax.annotate(f'{h:.1f}', xy=(rect.get_x() + rect.get_width() / 2, h),
                    xytext=(0, 3), textcoords='offset points', ha='center', va='bottom', fontsize=9.5, fontweight='bold')
    for rect in r2:
        h = rect.get_height()
        ax.annotate(f'{h:.1f}', xy=(rect.get_x() + rect.get_width() / 2, h),
                    xytext=(0, 3), textcoords='offset points', ha='center', va='bottom', fontsize=9.5, fontweight='bold')

    plt.tight_layout()
    plt.savefig(out_path)
    plt.close(fig)
    print(f'[OK] Сохранён график пропускной способности: {out_path}')


def main():
    parser = argparse.ArgumentParser(description='Построение графиков для ЛР №4 (Вариант 14) по файлу results.csv')
    parser.add_argument('--csv', default='results.csv', help='Путь к входному CSV-файлу (по умолчанию: results.csv)')
    parser.add_argument('--series', default='INDIVIDUALIZED', choices=['STANDARD', 'INDIVIDUALIZED'],
                        help='Серия экспериментов для построения (по умолчанию: INDIVIDUALIZED)')
    parser.add_argument('--out-dir', default='.', help='Каталог для сохранения PNG-графиков')
    args = parser.parse_args()

    if not os.path.isfile(args.csv):
        print(f'[ОШИБКА] Файл "{args.csv}" не найден. Сначала запустите: lab4.exe --bench --csv {args.csv}')
        sys.exit(1)

    os.makedirs(args.out_dir, exist_ok=True)
    setup_style()

    df = pd.read_csv(args.csv)
    required_cols = {
        'Series', 'Config', 'Mode', 'Writers', 'Readers',
        'OpsPerThread', 'Run', 'ElapsedMs', 'ThroughputOpsSec',
        'AvgWriterWaitMs', 'AvgReaderWaitMs', 'Violations'
    }
    missing = required_cols - set(df.columns)
    if missing:
        print(f'[ОШИБКА] В CSV отсутствуют обязательные столбцы: {missing}')
        sys.exit(1)

    df_series = df[df['Series'] == args.series]
    if df_series.empty:
        print(f'[ОШИБКА] В файле {args.csv} нет данных для серии "{args.series}".')
        sys.exit(1)

    series_title = 'Индивидуальная серия (STUDENT_ID=062)' if args.series == 'INDIVIDUALIZED' else 'Стандартная серия'

    plot_execution_time(df_series, series_title, os.path.join(args.out_dir, 'chart_execution_time.png'))
    plot_wait_times(df_series, series_title, os.path.join(args.out_dir, 'chart_wait_times.png'))
    plot_throughput(df_series, series_title, os.path.join(args.out_dir, 'chart_throughput.png'))


if __name__ == '__main__':
    main()
