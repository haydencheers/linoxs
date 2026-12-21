// SPDX-License-Identifier: GPL-2.0
import javax.swing.*;
import java.awt.*;
import java.awt.event.*;
public class Demo {
	public static void main(String[] a) {
		SwingUtilities.invokeLater(() -> {
			JFrame f = new JFrame("Swing demo");
			JMenuBar b = new JMenuBar();
			JMenu m = new JMenu("File"), s = new JMenu("More");
			JTextArea t = new JTextArea("text here", 10, 40);
			JMenuItem d = new JMenuItem("Dialog");
			d.addActionListener(e -> JOptionPane.showMessageDialog(f, "A message"));
			m.add(d); s.add(new JMenuItem("Inner")); m.add(s);
			m.addSeparator();
			JMenuItem q = new JMenuItem("Quit"); q.addActionListener(e -> System.exit(0)); m.add(q);
			b.add(m); f.setJMenuBar(b);
			JComboBox<String> c = new JComboBox<>(new String[]{"one", "two", "three"});
			JButton k = new JButton("Button"); k.setToolTipText("A tip"); k.addActionListener(e -> t.append(" pressed"));
			JPanel p = new JPanel(); p.add(c); p.add(k);
			f.add(new JScrollPane(t)); f.add(p, BorderLayout.SOUTH);
			f.setDefaultCloseOperation(JFrame.EXIT_ON_CLOSE);
			f.pack(); f.setVisible(true);
		});
	}
}
